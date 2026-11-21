/*
 * Copyright (c) 2026-present, the Gribble developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <QDataStream>
#include <QJsonArray>
#include <QRegularExpression>
#include <QTemporaryFile>
#include <QXmlStreamReader>
#include <QtEndian>
#include <UI/Qt/Tidal/TidalPlayer.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstring>
#include <gst/gst.h>
#include <limits>
#include <mutex>
#include <numbers>
#include <optional>

namespace Ladybird {

namespace {

constexpr auto fixture_uri = "gribble-tidal-fixture:/tone.wav";
constexpr auto dash_uri_prefix = "data:application/dash+xml;base64,";
constexpr auto maximum_manifest_uri_size = 512 * 1024;
constexpr auto maximum_media_uri_size = 16 * 1024;
constexpr qint64 preview_fixture_duration_ms = 3000;
constexpr qint64 maximum_preview_duration_ms = 30'000;
constexpr auto visualization_interval_ms = 42;
constexpr size_t pcm_window_size = 256;
constexpr size_t maximum_pcm_buffer_size = 256 * 1024;

struct PcmWindow {
    std::array<float, pcm_window_size> mono {};
    int sample_rate { 0 };
    std::optional<qint64> stream_timestamp_ms;
};

class PcmCapture {
public:
    static GstPadProbeReturn observe(GstPad* pad, GstPadProbeInfo* info, gpointer context)
    {
        auto const& capture = *static_cast<std::shared_ptr<PcmCapture>*>(context);
        if (auto* buffer = GST_PAD_PROBE_INFO_BUFFER(info))
            capture->capture(pad, buffer);
        return GST_PAD_PROBE_OK;
    }

    std::optional<PcmWindow> take()
    {
        std::unique_lock lock(m_lock, std::try_to_lock);
        if (!lock || !m_pending)
            return {};
        m_pending = false;
        return m_window;
    }

private:
    enum class Encoding { S16, S24, S32, F32 };

    struct Format {
        Encoding encoding;
        size_t sample_size;
        bool little_endian;
    };

    static std::optional<Format> parse_format(QByteArrayView name)
    {
        bool little_endian = name.endsWith("LE");
        if (!little_endian && !name.endsWith("BE"))
            return {};
        name.chop(2);
        if (name == "S16")
            return Format { Encoding::S16, 2, little_endian };
        if (name == "S24")
            return Format { Encoding::S24, 3, little_endian };
        if (name == "S32")
            return Format { Encoding::S32, 4, little_endian };
        if (name == "F32")
            return Format { Encoding::F32, 4, little_endian };
        return {};
    }

    static float decode(guint8 const* sample, Format format)
    {
        switch (format.encoding) {
        case Encoding::S16: {
            auto value = format.little_endian ? qFromLittleEndian<qint16>(sample) : qFromBigEndian<qint16>(sample);
            return static_cast<float>(value) / 32768.0f;
        }
        case Encoding::S24: {
            auto high = static_cast<qint8>(sample[format.little_endian ? 2 : 0]);
            auto low = sample[format.little_endian ? 0 : 2];
            auto value = static_cast<int>(high) * 65536 + static_cast<int>(sample[1]) * 256 + low;
            return static_cast<float>(value) / 8388608.0f;
        }
        case Encoding::S32: {
            auto value = format.little_endian ? qFromLittleEndian<qint32>(sample) : qFromBigEndian<qint32>(sample);
            return static_cast<float>(value) / 2147483648.0f;
        }
        case Encoding::F32: {
            auto bits = format.little_endian ? qFromLittleEndian<quint32>(sample) : qFromBigEndian<quint32>(sample);
            auto value = std::bit_cast<float>(bits);
            return std::isfinite(value) ? std::clamp(value, -1.0f, 1.0f) : 0.0f;
        }
        }
        return 0.0f;
    }

    void capture(GstPad* pad, GstBuffer* buffer)
    {
        std::unique_lock lock(m_lock, std::try_to_lock);
        if (!lock)
            return;
        auto now = std::chrono::steady_clock::now();
        if (now < m_next_capture)
            return;
        m_next_capture = now + std::chrono::milliseconds(visualization_interval_ms);
        if (gst_buffer_get_size(buffer) > maximum_pcm_buffer_size)
            return;

        int rate = 0;
        int channels = 0;
        std::optional<Format> format;
        if (auto* caps = gst_pad_get_current_caps(pad)) {
            if (gst_caps_is_fixed(caps)) {
                auto* structure = gst_caps_get_structure(caps, 0);
                if (gst_structure_has_name(structure, "audio/x-raw") && QByteArrayView(gst_structure_get_string(structure, "layout")) == "interleaved"
                    && gst_structure_get_int(structure, "rate", &rate) && gst_structure_get_int(structure, "channels", &channels))
                    format = parse_format(gst_structure_get_string(structure, "format"));
            }
            gst_caps_unref(caps);
        }
        if (!format || rate < 8000 || rate > 384000 || channels < 1 || channels > 8)
            return;

        GstMapInfo map;
        if (!gst_buffer_map(buffer, &map, GST_MAP_READ))
            return;
        size_t frame_size = format->sample_size * channels;
        auto count = std::min(pcm_window_size, map.size / frame_size);
        if (count > 0) {
            m_window = {};
            m_window.sample_rate = rate;
            if (GST_BUFFER_PTS_IS_VALID(buffer))
                m_window.stream_timestamp_ms = GST_BUFFER_PTS(buffer) / GST_MSECOND;
            for (size_t frame = 0; frame < count; ++frame) {
                auto* sample = map.data + frame * frame_size;
                float sum = 0.0f;
                for (int channel = 0; channel < channels; ++channel)
                    sum += decode(sample + channel * format->sample_size, *format);
                m_window.mono[frame] = sum / channels;
            }
            m_pending = true;
        }
        gst_buffer_unmap(buffer, &map);
    }

    std::mutex m_lock;
    PcmWindow m_window;
    std::chrono::steady_clock::time_point m_next_capture;
    bool m_pending { false };
};

// Frame contract for the native producer and any future Rust producer. PCM is
// normalized mono, waveform buckets preserve the stronger signed sample, and
// spectrum buckets hold peak linear amplitudes across adjacent positive bins.
// The bridge adds the stream generation and schema version.
QJsonObject audio_frame(PcmWindow const& frame, qint64 timestamp_ms)
{
    static auto const hann_window = [] {
        std::array<float, pcm_window_size> window {};
        for (size_t i = 0; i < window.size(); ++i)
            window[i] = 0.5f * (1.0f - std::cos(2.0f * std::numbers::pi_v<float> * i / (window.size() - 1)));
        return window;
    }();

    std::array<std::complex<float>, pcm_window_size> fft {};
    for (size_t i = 0, reversed = 0; i < fft.size(); ++i) {
        fft[reversed] = frame.mono[i] * hann_window[i];
        for (size_t mask = fft.size() / 2; mask > 0; mask /= 2) {
            reversed ^= mask;
            if (reversed & mask)
                break;
        }
    }
    for (size_t span = 2; span <= fft.size(); span *= 2) {
        auto rotation = std::polar(1.0f, -2.0f * std::numbers::pi_v<float> / span);
        for (size_t group = 0; group < fft.size(); group += span) {
            std::complex<float> twiddle { 1.0f };
            for (size_t bin = group; bin < group + span / 2; ++bin) {
                auto even = fft[bin];
                auto odd = fft[bin + span / 2] * twiddle;
                fft[bin] = even + odd;
                fft[bin + span / 2] = even - odd;
                twiddle *= rotation;
            }
        }
    }

    QJsonArray waveform;
    for (size_t i = 0; i < frame.mono.size(); i += 2) {
        auto first = frame.mono[i];
        auto second = frame.mono[i + 1];
        waveform.append(std::abs(first) >= std::abs(second) ? first : second);
    }
    QJsonArray spectrum;
    for (size_t i = 1; i <= fft.size() / 2; i += 2) {
        auto peak = std::max(std::abs(fft[i]), std::abs(fft[i + 1]));
        spectrum.append(std::clamp(4.0f * peak / fft.size(), 0.0f, 1.0f));
    }

    return {
        { QStringLiteral("sampleRate"), frame.sample_rate },
        { QStringLiteral("waveform"), waveform },
        { QStringLiteral("spectrum"), spectrum },
        { QStringLiteral("timestampMs"), timestamp_ms },
    };
}

bool is_allowed_media_uri(QUrl const& url)
{
    if (!url.isValid() || url.scheme() != QStringLiteral("https") || url.authority().contains(u'@') || url.hasFragment() || url.port(443) != 443)
        return false;

    auto host = url.host().toLower();
    return host == QStringLiteral("tidal.com") || host.endsWith(QStringLiteral(".tidal.com"))
        || host == QStringLiteral("tidalhifi.com") || host.endsWith(QStringLiteral(".tidalhifi.com"));
}

bool is_progressive_audio_uri(QUrl const& url)
{
    if (!is_allowed_media_uri(url) || url.toEncoded().size() > maximum_media_uri_size)
        return false;
    auto path = url.path().toLower();
    return path.endsWith(u".flac") || path.endsWith(u".m4a") || path.endsWith(u".mp4")
        || path.endsWith(u".aac") || path.endsWith(u".opus") || path.endsWith(u".ogg") || path.endsWith(u".wav");
}

struct MediaPolicy {
    // The synthetic in-process test harness supplies a loopback origin. The
    // application never constructs this override from settings or the bridge.
    QUrl fixture_origin;

    bool allows_network_uri(QUrl const& url) const
    {
        if (!fixture_origin.isEmpty())
            return url.isValid() && url.scheme() == fixture_origin.scheme() && url.host() == fixture_origin.host()
                && url.port() == fixture_origin.port() && !url.authority().contains(u'@') && !url.hasFragment();
        return is_allowed_media_uri(url);
    }
};

struct DashAudio {
    QUrl transport_probe;
    std::optional<qint64> end_ms;
};

std::optional<qint64> duration_ms(QStringView value)
{
    // Media durations have fixed units. Reject calendar units and floor
    // sub-millisecond fractions so a clip can never grow while being parsed.
    static QRegularExpression const pattern(QStringLiteral("\\AP(?:([0-9]{1,6})D)?T(?:([0-9]{1,6})H)?(?:([0-9]{1,6})M)?(?:([0-9]{1,6})(?:\\.([0-9]{1,9}))?S)?\\z"));
    if (value.size() > 40)
        return {};
    auto match = pattern.match(value.toString());
    if (!match.hasMatch() || match.lastCapturedIndex() == 0)
        return {};

    auto seconds = ((match.captured(1).toLongLong() * 24 + match.captured(2).toLongLong()) * 60 + match.captured(3).toLongLong()) * 60 + match.captured(4).toLongLong();
    auto millis = match.captured(5).left(3).leftJustified(3, u'0').toLongLong();
    auto total = seconds * 1000 + millis;
    if (total > std::numeric_limits<qint64>::max() / static_cast<qint64>(GST_MSECOND))
        return {};
    return total;
}

bool update_end(QXmlStreamAttributes const& attributes, QStringView name, std::optional<qint64>& end_ms)
{
    if (!attributes.hasAttribute(name))
        return true;
    auto duration = duration_ms(attributes.value(name));
    if (!duration || *duration <= 0)
        return false;
    end_ms = std::min(end_ms.value_or(*duration), *duration);
    return true;
}

bool check_media_reference(QStringView value, bool is_template, MediaPolicy const& policy, QUrl& transport_probe)
{
    auto original = value.trimmed().toString();
    if (original.isEmpty() || original.size() > maximum_media_uri_size || original.startsWith(u"//") || original.contains(u'\\'))
        return false;

    auto reference = original;
    if (is_template && original.contains(u'$')) {
        // Exercise template URL syntax without broadening the possible origin.
        // Numeric substitutions and the restricted representation ID are path
        // or query data only, never pieces of an authority.
        if (auto scheme_separator = original.indexOf(u"://"); scheme_separator >= 0) {
            auto authority_end = original.indexOf(QRegularExpression(QStringLiteral("[/ ?#]")), scheme_separator + 3);
            if (original.left(authority_end < 0 ? original.size() : authority_end).contains(u'$'))
                return false;
        }
        static QRegularExpression const placeholder(QStringLiteral("\\A(?:RepresentationID|(?:Number|Bandwidth|Time|SubNumber)(?:%0[1-9]d)?)\\z"));
        reference.clear();
        for (qsizetype i = 0; i < original.size(); ++i) {
            auto ch = original[i];
            if (ch != u'$') {
                reference += ch;
                continue;
            }
            auto end = original.indexOf(u'$', i + 1);
            if (end == i + 1) {
                reference += u'$';
                i = end;
                continue;
            }
            if (end < 0 || !placeholder.match(original.mid(i + 1, end - i - 1)).hasMatch())
                return false;
            reference += u'1';
            i = end;
        }
    }

    QUrl url(reference, QUrl::StrictMode);
    if (!url.isValid() || url.hasFragment())
        return false;
    if (url.isRelative())
        return url.authority().isEmpty() && !url.path(QUrl::FullyDecoded).startsWith(u"//") && !url.path(QUrl::FullyDecoded).contains(u'\\');
    if (!policy.allows_network_uri(url))
        return false;
    if (transport_probe.isEmpty())
        transport_probe = url;
    return true;
}

std::optional<DashAudio> validate_dash(QByteArray const& uri, bool preview, MediaPolicy const& policy = {})
{
    if (uri.size() > maximum_manifest_uri_size || !uri.startsWith(dash_uri_prefix))
        return {};

    auto data = QByteArray::fromBase64Encoding(uri.mid(sizeof("data:application/dash+xml;base64,") - 1), QByteArray::AbortOnBase64DecodingErrors);
    if (!data)
        return {};

    QXmlStreamReader reader(data.decoded);
    QList<QString> ancestors;
    unsigned periods = 0;
    bool is_audio = false;
    bool has_representation = false;
    DashAudio media;
    while (!reader.atEnd()) {
        auto element = reader.readNext();
        if (element == QXmlStreamReader::DTD || element == QXmlStreamReader::EntityReference)
            return {};
        if (element == QXmlStreamReader::EndElement) {
            ancestors.removeLast();
            continue;
        }
        if (element != QXmlStreamReader::StartElement)
            continue;

        if (ancestors.size() == 32)
            return {};
        auto name = reader.name();
        if (reader.namespaceUri() != u"urn:mpeg:dash:schema:mpd:2011")
            return {};
        QStringView parent = ancestors.isEmpty() ? QStringView {} : QStringView { ancestors.last() };
        if (parent.isEmpty()) {
            if (name != u"MPD")
                return {};
            if (auto type = reader.attributes().value(u"type"); !type.isEmpty() && type != u"static")
                return {};
            if (preview && !update_end(reader.attributes(), u"mediaPresentationDuration", media.end_ms))
                return {};
        } else if (name == u"Period") {
            if (parent != u"MPD" || (++periods > 1 && preview))
                return {};
            if (preview && reader.attributes().hasAttribute(u"start")) {
                auto start = reader.attributes().value(u"start");
                if (duration_ms(start) != 0 || std::any_of(start.begin(), start.end(), [](QChar ch) { return ch >= u'1' && ch <= u'9'; }))
                    return {};
            }
            if (preview && !update_end(reader.attributes(), u"duration", media.end_ms))
                return {};
        } else if (name == u"AdaptationSet") {
            if (parent != u"Period")
                return {};
            is_audio = reader.attributes().value(u"contentType") == u"audio" || reader.attributes().value(u"mimeType").startsWith(u"audio/");
        } else if (name == u"Representation") {
            if (parent != u"AdaptationSet")
                return {};
            auto mime = reader.attributes().value(u"mimeType");
            if (mime.isEmpty() ? !is_audio : !mime.startsWith(u"audio/"))
                return {};
            static QRegularExpression const safe_id(QStringLiteral("\\A[A-Za-z0-9_-]{1,80}\\z"));
            if (reader.attributes().hasAttribute(u"id") && !safe_id.match(reader.attributes().value(u"id").toString()).hasMatch())
                return {};
            has_representation = true;
        } else if (name == u"ProgramInformation" || name == u"ServiceDescription") {
            if (parent != u"MPD")
                return {};
        } else if (name == u"Title" || name == u"Source" || name == u"Copyright") {
            if (parent != u"ProgramInformation")
                return {};
        } else if (name != u"BaseURL" && name != u"SegmentTemplate" && name != u"SegmentTimeline" && name != u"S"
            && name != u"SegmentBase" && name != u"Initialization" && name != u"RepresentationIndex"
            && name != u"SegmentList" && name != u"SegmentURL" && name != u"AudioChannelConfiguration" && name != u"Role") {
            // Never hand protection, XLink, live-update, content steering,
            // unknown extension elements, or alternate feeds to the demuxer.
            return {};
        }

        for (auto const& attr : reader.attributes()) {
            if (attr.namespaceUri() == u"http://www.w3.org/1999/xlink"
                || (attr.namespaceUri() == u"http://www.w3.org/XML/1998/namespace" && attr.name() == u"base") || attr.name() == u"href")
                return {};
            if (attr.name() == u"media" || attr.name() == u"initialization" || attr.name() == u"sourceURL"
                || attr.name() == u"index" || attr.name() == u"bitstreamSwitching") {
                if (!check_media_reference(attr.value(), name == u"SegmentTemplate", policy, media.transport_probe))
                    return {};
            }
        }

        if (name == u"BaseURL") {
            if (parent != u"MPD" && parent != u"Period" && parent != u"AdaptationSet" && parent != u"Representation")
                return {};
            if (!check_media_reference(reader.readElementText(), false, policy, media.transport_probe))
                return {};
        } else {
            ancestors.append(name.toString());
        }
    }

    if (reader.hasError() || media.transport_probe.isEmpty() || !has_representation)
        return {};
    return media;
}

std::unique_ptr<QTemporaryFile> create_fixture()
{
    constexpr int sample_rate = 22050;
    constexpr int duration_seconds = 5;
    constexpr int samples = sample_rate * duration_seconds;
    constexpr double pi = 3.141592653589793;

    auto file = std::make_unique<QTemporaryFile>();
    if (!file->open())
        return {};

    QDataStream wav(file.get());
    wav.setByteOrder(QDataStream::LittleEndian);
    wav.writeRawData("RIFF", 4);
    wav << quint32(36 + 2 * samples);
    wav.writeRawData("WAVEfmt ", 8);
    wav << quint32(16) << quint16(1) << quint16(1) << quint32(sample_rate) << quint32(sample_rate * 2) << quint16(2) << quint16(16);
    wav.writeRawData("data", 4);
    wav << quint32(2 * samples);

    for (int i = 0; i < samples; ++i) {
        double seconds = static_cast<double>(i) / sample_rate;
        double tone = std::sin(2 * pi * 392 * seconds) + 0.5 * std::sin(2 * pi * 523.25 * seconds) + 0.3 * std::sin(2 * pi * 659.25 * seconds);
        double envelope = std::min({ 1.0, 12 * seconds, 6 * (duration_seconds - seconds) });
        wav << qint16(2400 * tone * envelope);
    }

    if (wav.status() != QDataStream::Ok || !file->flush())
        return {};
    return file;
}

bool configure_http_source(GstElement* source)
{
    auto* factory = gst_element_get_factory(source);
    auto* name = factory ? GST_OBJECT_NAME(factory) : nullptr;
    if (!name || (std::strcmp(name, "souphttpsrc") != 0 && std::strcmp(name, "curlhttpsrc") != 0))
        return false;

    auto* klass = G_OBJECT_GET_CLASS(source);
    auto* redirect = g_object_class_find_property(klass, "automatic-redirect");
    auto* strict_tls = g_object_class_find_property(klass, "ssl-strict");
    if (!redirect || !G_IS_PARAM_SPEC_BOOLEAN(redirect) || !strict_tls || !G_IS_PARAM_SPEC_BOOLEAN(strict_tls))
        return false;
    g_object_set(source, "automatic-redirect", FALSE, "ssl-strict", TRUE, nullptr);

    auto* timeout = g_object_class_find_property(klass, "timeout");
    if (timeout && G_IS_PARAM_SPEC_UINT(timeout))
        g_object_set(source, "timeout", 10u, nullptr);
    else if (timeout && G_IS_PARAM_SPEC_INT(timeout))
        g_object_set(source, "timeout", 10, nullptr);
    return true;
}

struct SourceGuard {
    QByteArray root_uri;
    MediaPolicy policy;
    bool dash { false };
    std::atomic_bool selected_dash { false };

    bool allows(GstElement* element) const
    {
        auto* handler = GST_URI_HANDLER(element);
        char* raw = gst_uri_handler_get_uri(handler);
        QByteArray uri(raw);
        g_free(raw);
        auto* factory = gst_element_get_factory(element);
        auto* factory_name = factory ? GST_OBJECT_NAME(factory) : nullptr;
        if (uri == root_uri && factory_name) {
            if (dash && std::strcmp(factory_name, "dataurisrc") == 0)
                return true;
            if (root_uri.startsWith("file:") && std::strcmp(factory_name, "filesrc") == 0)
                return true;
        }
        return policy.allows_network_uri(QUrl::fromEncoded(uri, QUrl::StrictMode)) && configure_http_source(element);
    }
};

void guard_source(GstElement* element, SourceGuard const& guard)
{
    if (!GST_IS_URI_HANDLER(element) || gst_uri_handler_get_uri_type(GST_URI_HANDLER(element)) != GST_URI_SRC || guard.allows(element))
        return;
    // An adaptive stream bin can arrive pre-populated. Lock a disallowed
    // handler before its parent can drive it to PAUSED and start a request.
    gst_element_set_locked_state(element, TRUE);
    GST_ELEMENT_ERROR(element, RESOURCE, OPEN_READ, ("Gribble blocked an unsupported media source."), (nullptr));
}

void watch_sources(GstBin*, GstBin*, GstElement* element, gpointer data)
{
    auto const& guard = *static_cast<SourceGuard*>(data);
    guard_source(element, guard);
    if (!GST_IS_BIN(element))
        return;

    // Legacy adaptive demux assembles URI handler + queue in a bin before
    // parenting it. Also inspect these existing descendants synchronously.
    auto* iterator = gst_bin_iterate_recurse(GST_BIN(element));
    GValue child = G_VALUE_INIT;
    while (true) {
        auto result = gst_iterator_next(iterator, &child);
        if (result == GST_ITERATOR_RESYNC) {
            gst_iterator_resync(iterator);
            continue;
        }
        if (result != GST_ITERATOR_OK)
            break;
        guard_source(GST_ELEMENT(g_value_get_object(&child)), guard);
        g_value_reset(&child);
    }
    if (G_VALUE_TYPE(&child))
        g_value_unset(&child);
    gst_iterator_free(iterator);
}

gint choose_demuxer(GstElement*, GstPad*, GstCaps*, GstElementFactory* factory, gpointer data)
{
    // GstAutoplugSelectResult is internal to the playback plugin.
    constexpr gint try_factory = 0;
    constexpr gint skip_factory = 2;
    auto& guard = *static_cast<SourceGuard*>(data);
    auto* name = GST_OBJECT_NAME(factory);
    if (std::strcmp(name, "dashdemux") == 0)
        return guard.dash && !guard.selected_dash.exchange(true) ? try_factory : skip_factory;
    auto* klass = gst_element_factory_get_metadata(factory, GST_ELEMENT_METADATA_KLASS);
    // Avoid alternate adaptive downloaders or an adaptive feed discovered in
    // a segment. Only the original, validated MPD can initiate such a graph.
    return klass && std::strstr(klass, "Adaptive") ? skip_factory : try_factory;
}

void link_audio(GstElement*, GstPad* pad, gpointer data)
{
    auto* converter = GST_ELEMENT(data);
    auto* caps = gst_pad_get_current_caps(pad);
    if (!caps)
        return;
    bool audio = gst_caps_is_fixed(caps) && gst_structure_has_name(gst_caps_get_structure(caps, 0), "audio/x-raw");
    gst_caps_unref(caps);
    if (!audio)
        return;

    auto* sink_pad = gst_element_get_static_pad(converter, "sink");
    if (sink_pad) {
        if (!gst_pad_is_linked(sink_pad) && GST_PAD_LINK_FAILED(gst_pad_link(pad, sink_pad))) {
            GST_ELEMENT_ERROR(converter, CORE, NEGOTIATION, ("Gribble could not link decoded audio."), (nullptr));
        }
        gst_object_unref(sink_pad);
    }
}

GstElement* create_audio_sink()
{
    if (auto* sink = gst_element_factory_make("pulsesink", nullptr)) {
        auto* properties = gst_structure_new("props",
            "application.name", G_TYPE_STRING, "Gribble",
            "application.id", G_TYPE_STRING, "gribble",
            "media.role", G_TYPE_STRING, "music",
            nullptr);
        g_object_set(sink, "client-name", "Gribble", "stream-properties", properties, nullptr);
        gst_structure_free(properties);
        return sink;
    }
    return gst_element_factory_make("autoaudiosink", nullptr);
}

struct AudioPipeline {
    GstElement* pipeline;
    GstElement* sink;
    GstElement* volume;
};

bool has_guarded_transport(QUrl const& probe)
{
    auto uri = probe.toEncoded();
    auto* source = gst_element_make_from_uri(GST_URI_SRC, uri.constData(), nullptr, nullptr);
    if (!source)
        return false;
    auto supported = configure_http_source(source);
    gst_object_unref(source);
    return supported;
}

std::optional<AudioPipeline> create_pipeline(QByteArray const& uri, bool dash, MediaPolicy const& policy)
{
    auto* pipeline = gst_pipeline_new(nullptr);
    auto* decoder = gst_element_factory_make("uridecodebin", nullptr);
    auto* converter = gst_element_factory_make("audioconvert", nullptr);
    auto* resampler = gst_element_factory_make("audioresample", nullptr);
    auto* volume = gst_element_factory_make("volume", nullptr);
    auto* sink = create_audio_sink();
    if (!pipeline || !decoder || !converter || !resampler || !volume || !sink) {
        for (auto* element : { pipeline, decoder, converter, resampler, volume, sink }) {
            if (element)
                gst_object_unref(element);
        }
        return {};
    }
    gst_object_ref_sink(pipeline);
    gst_bin_add_many(GST_BIN(pipeline), decoder, converter, resampler, volume, sink, nullptr);
    if (!gst_element_link_many(converter, resampler, volume, sink, nullptr)) {
        gst_object_unref(pipeline);
        return {};
    }

    // The legacy URI decoder uses the same DASH demuxer as SONE. Its normal
    // adaptive buffer uses time and byte limits. We do not follow bus redirects.
    g_object_set(decoder, "uri", uri.constData(), "buffer-duration", gint64(30 * GST_SECOND),
        "buffer-size", 40 * 1024 * 1024, "use-buffering", TRUE, nullptr);
    auto* guard = new SourceGuard { uri, policy, dash };
    g_signal_connect(decoder, "autoplug-select", G_CALLBACK(choose_demuxer), guard);
    g_signal_connect(decoder, "pad-added", G_CALLBACK(link_audio), converter);
    g_signal_connect_data(pipeline, "deep-element-added", G_CALLBACK(watch_sources), guard,
        [](gpointer data, GClosure*) { delete static_cast<SourceGuard*>(data); }, G_CONNECT_DEFAULT);
    return AudioPipeline { pipeline, sink, volume };
}

}

struct TidalPlayer::Visualization {
    explicit Visualization(GstPad* sink_pad)
        : pad(sink_pad)
        , capture(std::make_shared<PcmCapture>())
    {
        timer.setInterval(visualization_interval_ms);
        // The pipeline can deliver one final buffer while the GUI detaches.
        // Its probe context owns the capture and never points into the player.
        auto* context = new std::shared_ptr<PcmCapture>(capture);
        probe = gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, &PcmCapture::observe, context, [](gpointer data) {
            delete static_cast<std::shared_ptr<PcmCapture>*>(data);
        });
    }

    ~Visualization()
    {
        timer.stop();
        if (probe)
            gst_pad_remove_probe(pad, probe);
        gst_object_unref(pad);
    }

    GstPad* pad;
    std::shared_ptr<PcmCapture> capture;
    QTimer timer;
    gulong probe { 0 };
    bool published_frame { false };
};

TidalPlayer::TidalPlayer(QObject* parent)
    : QObject(parent)
{
    m_timer.setInterval(150);
    connect(&m_timer, &QTimer::timeout, this, &TidalPlayer::poll);
}

TidalPlayer::~TidalPlayer()
{
    clear_pipeline(false);
}

void TidalPlayer::clear_pipeline(bool publish_empty_visualization)
{
    ++m_generation;
    m_timer.stop();
    stop_visualization(publish_empty_visualization);
    if (m_pipeline) {
        gst_element_set_state(m_pipeline, GST_STATE_NULL);
        if (m_bus)
            gst_object_unref(m_bus);
        gst_object_unref(m_pipeline);
        m_pipeline = nullptr;
        m_audio_sink = nullptr;
        m_volume_element = nullptr;
        m_bus = nullptr;
    }
    m_fixture_file.reset();
    m_play_requested = false;
    m_initial_clip_seek_pending = false;
    m_clip_end_ms.reset();
}

bool TidalPlayer::fail(QString message)
{
    clear_pipeline();
    m_state = State::Error;
    m_error = std::move(message);
    emit status_changed(status());
    return false;
}

bool TidalPlayer::supports_manifest(QUrl const& url, bool preview)
{
    auto media = validate_dash(url.toEncoded(), preview);
    return media.has_value() && (!preview || (media->end_ms && *media->end_ms <= maximum_preview_duration_ms));
}

bool TidalPlayer::supports_direct_source(QUrl const& url)
{
    return is_allowed_media_uri(url) && url.toEncoded().size() <= maximum_media_uri_size;
}

bool TidalPlayer::play(QUrl const& url, bool fixture, bool preview, bool direct)
{
    clear_pipeline();
    m_position_ms = 0;
    m_duration_ms = 0;
    m_buffer_percent = 100;
    m_error.clear();

    auto uri = url.toEncoded();
    QUrl transport_probe;
    bool dash = false;
    if (fixture) {
        if (uri != fixture_uri)
            return fail(tr("The audio fixture URL is invalid."));
        m_fixture_file = create_fixture();
        if (!m_fixture_file)
            return fail(tr("Could not prepare the local audio sample."));
        uri = QUrl::fromLocalFile(m_fixture_file->fileName()).toEncoded();
        if (preview)
            m_clip_end_ms = preview_fixture_duration_ms;
    } else if (!(direct && supports_direct_source(url)) && !is_progressive_audio_uri(url)) {
        if (!uri.startsWith(dash_uri_prefix))
            return fail(tr("The provider returned an unsupported audio source."));
        auto media = validate_dash(uri, preview);
        if (!media)
            return fail(tr("Gribble cannot play this DASH stream while preserving its format and playback limits."));
        m_clip_end_ms = media->end_ms;
        transport_probe = media->transport_probe;
        dash = true;
    } else {
        transport_probe = url;
    }
    if (preview && (!m_clip_end_ms || *m_clip_end_ms > maximum_preview_duration_ms))
        return fail(tr("The provider did not supply a supported preview duration."));

    static bool const gstreamer_available = gst_init_check(nullptr, nullptr, nullptr);
    if (!gstreamer_available)
        return fail(tr("GStreamer could not initialize."));

    if (!transport_probe.isEmpty() && !has_guarded_transport(transport_probe))
        return fail(tr("No supported HTTPS source is available for this audio."));
    if (dash) {
        auto* demuxer = gst_element_factory_find("dashdemux");
        if (!demuxer)
            return fail(tr("The GStreamer DASH plugin is unavailable."));
        gst_object_unref(demuxer);
    }

    auto graph = create_pipeline(uri, dash, {});
    if (!graph)
        return fail(tr("The GStreamer playback components are unavailable."));
    m_pipeline = graph->pipeline;
    m_audio_sink = graph->sink;
    m_volume_element = graph->volume;
    g_object_set(m_volume_element, "volume", m_volume, "mute", static_cast<gboolean>(m_muted), nullptr);

    m_bus = gst_element_get_bus(m_pipeline);
    if (!m_bus)
        return fail(tr("Could not monitor the audio output."));
    m_play_requested = true;
    m_state = State::Loading;
    m_initial_clip_seek_pending = m_clip_end_ms.has_value();
    // Never let a bounded source reach PLAYING before the demuxer accepts its stop time.
    auto initial_state = m_initial_clip_seek_pending ? GST_STATE_PAUSED : GST_STATE_PLAYING;
    if (gst_element_set_state(m_pipeline, initial_state) == GST_STATE_CHANGE_FAILURE)
        return fail(tr("GStreamer could not start playback."));

    m_timer.start();
    emit status_changed(status());
    return true;
}

void TidalPlayer::pause()
{
    if (!m_pipeline)
        return;
    m_play_requested = false;
    if (gst_element_set_state(m_pipeline, GST_STATE_PAUSED) == GST_STATE_CHANGE_FAILURE) {
        fail(tr("Could not pause the audio."));
        return;
    }
    update_position();
    m_state = State::Paused;
    m_timer.stop();
    stop_visualization();
    emit status_changed(status());
}

void TidalPlayer::resume()
{
    if (!m_pipeline)
        return;
    m_play_requested = true;
    m_state = m_buffer_percent < 100 ? State::Buffering : State::Loading;
    if (!m_initial_clip_seek_pending && m_buffer_percent == 100 && gst_element_set_state(m_pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
        fail(tr("Could not resume the audio."));
        return;
    }
    m_timer.start();
    emit status_changed(status());
}

void TidalPlayer::stop()
{
    clear_pipeline();
    m_position_ms = 0;
    m_duration_ms = 0;
    m_buffer_percent = 100;
    m_state = State::Idle;
    m_error.clear();
    emit status_changed(status());
}

void TidalPlayer::seek(qint64 position_ms)
{
    if (!m_pipeline || m_initial_clip_seek_pending || m_duration_ms <= 0)
        return;
    position_ms = std::clamp(position_ms, qint64(0), m_duration_ms);
    if (seek_to(position_ms)) {
        m_position_ms = position_ms;
        emit status_changed(status());
    }
}

bool TidalPlayer::seek_to(qint64 position_ms)
{
    if (!m_clip_end_ms)
        return gst_element_seek_simple(m_pipeline, GST_FORMAT_TIME, static_cast<GstSeekFlags>(GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_KEY_UNIT), position_ms * GST_MSECOND);
    auto stop = *m_clip_end_ms * GST_MSECOND;
    auto start = std::min(position_ms, *m_clip_end_ms - 1) * GST_MSECOND;
    return gst_element_seek(m_pipeline, 1.0, GST_FORMAT_TIME,
        static_cast<GstSeekFlags>(GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_ACCURATE), GST_SEEK_TYPE_SET, start, GST_SEEK_TYPE_SET, stop);
}

void TidalPlayer::set_volume(double volume)
{
    if (!std::isfinite(volume))
        return;
    m_volume = std::clamp(volume, 0.0, 1.0);
    if (m_volume_element)
        g_object_set(m_volume_element, "volume", m_volume, nullptr);
    emit status_changed(status());
}

void TidalPlayer::set_muted(bool muted)
{
    m_muted = muted;
    if (m_volume_element)
        g_object_set(m_volume_element, "mute", static_cast<gboolean>(m_muted), nullptr);
    emit status_changed(status());
}

void TidalPlayer::set_visualization_enabled(bool enabled)
{
    if (m_visualization_enabled == enabled)
        return;
    m_visualization_enabled = enabled;
    if (!enabled) {
        stop_visualization();
        return;
    }
    if (m_state == State::Playing)
        start_visualization();
}

void TidalPlayer::start_visualization()
{
    if (!m_visualization_enabled || m_visualization || !m_audio_sink)
        return;

    auto* pad = gst_element_get_static_pad(m_audio_sink, "sink");
    if (!pad)
        return;

    m_visualization = std::make_unique<Visualization>(pad);
    if (!m_visualization->probe) {
        m_visualization.reset();
        return;
    }
    connect(&m_visualization->timer, &QTimer::timeout, this, &TidalPlayer::publish_visualization);
    m_visualization->timer.start();
}

void TidalPlayer::stop_visualization(bool publish_empty)
{
    if (!m_visualization)
        return;
    bool had_frame = m_visualization->published_frame;
    m_visualization.reset();
    if (publish_empty && had_frame) {
        emit visualization_frame({
            { QStringLiteral("sampleRate"), 0 },
            { QStringLiteral("waveform"), QJsonArray {} },
            { QStringLiteral("spectrum"), QJsonArray {} },
            { QStringLiteral("timestampMs"), 0 },
        });
    }
}

void TidalPlayer::publish_visualization()
{
    if (!m_visualization || m_state != State::Playing)
        return;
    auto window = m_visualization->capture->take();
    if (!window.has_value())
        return;
    m_visualization->published_frame = true;
    emit visualization_frame(audio_frame(*window, window->stream_timestamp_ms.value_or(m_position_ms)));
}

QJsonObject TidalPlayer::status() const
{
    char const* state = "idle";
    switch (m_state) {
    case State::Idle:
        break;
    case State::Loading:
        state = "loading";
        break;
    case State::Buffering:
        state = "buffering";
        break;
    case State::Playing:
        state = "playing";
        break;
    case State::Paused:
        state = "paused";
        break;
    case State::Ended:
        state = "ended";
        break;
    case State::Error:
        state = "error";
        break;
    }
    QJsonObject value {
        { QStringLiteral("state"), QString::fromLatin1(state) },
        { QStringLiteral("positionMs"), m_position_ms },
        { QStringLiteral("durationMs"), m_duration_ms },
        { QStringLiteral("bufferPercent"), m_buffer_percent },
        { QStringLiteral("volume"), m_volume },
        { QStringLiteral("muted"), m_muted },
    };
    if (!m_error.isEmpty())
        value.insert(QStringLiteral("error"), m_error);
    return value;
}

void TidalPlayer::update_position()
{
    gint64 time = 0;
    if (gst_element_query_position(m_pipeline, GST_FORMAT_TIME, &time) && time >= 0)
        m_position_ms = time / GST_MSECOND;
    if (gst_element_query_duration(m_pipeline, GST_FORMAT_TIME, &time) && time >= 0)
        m_duration_ms = time / GST_MSECOND;
    if (m_clip_end_ms) {
        m_position_ms = std::min(m_position_ms, *m_clip_end_ms);
        m_duration_ms = m_duration_ms > 0 ? std::min(m_duration_ms, *m_clip_end_ms) : *m_clip_end_ms;
    }
}

void TidalPlayer::poll()
{
    auto previous_generation = m_generation;
    for (int i = 0; m_bus && i < 64; ++i) {
        auto* message = gst_bus_pop(m_bus);
        if (!message)
            break;
        auto message_type = GST_MESSAGE_TYPE(message);

        if (message_type == GST_MESSAGE_ERROR) {
            GError* error = nullptr;
            gst_message_parse_error(message, &error, nullptr);
            bool resource_error = error && error->domain == GST_RESOURCE_ERROR;
            g_clear_error(&error);
            gst_message_unref(message);
            fail(resource_error ? tr("GStreamer could not read the audio source or open the output.") : tr("GStreamer could not decode this audio."));
            return;
        }

        if (message_type == GST_MESSAGE_EOS) {
            gst_message_unref(message);
            if (m_initial_clip_seek_pending) {
                fail(tr("The source ended before Gribble could apply its playback limits."));
                return;
            }
            update_position();
            m_position_ms = m_duration_ms;
            m_state = State::Ended;
            clear_pipeline();
            emit status_changed(status());
            if (m_generation == previous_generation + 1)
                emit ended();
            return;
        }

        if (message_type == GST_MESSAGE_BUFFERING) {
            gst_message_parse_buffering(message, &m_buffer_percent);
            if (m_play_requested && !m_initial_clip_seek_pending) {
                auto buffering = m_buffer_percent < 100;
                if (gst_element_set_state(m_pipeline, buffering ? GST_STATE_PAUSED : GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
                    gst_message_unref(message);
                    fail(tr("GStreamer could not change the audio buffering state."));
                    return;
                }
                if (buffering)
                    m_state = State::Buffering;
            }
        } else if (message_type == GST_MESSAGE_STATE_CHANGED && GST_MESSAGE_SRC(message) == GST_OBJECT(m_pipeline)) {
            GstState new_state;
            gst_message_parse_state_changed(message, nullptr, &new_state, nullptr);
            if (new_state == GST_STATE_PLAYING && m_play_requested && m_buffer_percent == 100)
                m_state = State::Playing;
        }

        gst_message_unref(message);
    }

    if (m_pipeline) {
        if (m_initial_clip_seek_pending) {
            GstState state;
            if (gst_element_get_state(m_pipeline, &state, nullptr, 0) == GST_STATE_CHANGE_SUCCESS && state == GST_STATE_PAUSED) {
                if (!seek_to(0)) {
                    fail(tr("Gribble could not enforce this source’s playback limits."));
                    return;
                }
                m_initial_clip_seek_pending = false;
                if (m_play_requested && m_buffer_percent == 100 && gst_element_set_state(m_pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
                    fail(tr("GStreamer could not start the bounded audio source."));
                    return;
                }
            }
        }
        update_position();
        if (m_state == State::Playing)
            start_visualization();
        else
            stop_visualization();
        emit status_changed(status());
    }
}

}
