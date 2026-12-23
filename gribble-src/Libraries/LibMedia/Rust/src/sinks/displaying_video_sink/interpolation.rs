// SPDX-License-Identifier: BSD-2-Clause

use super::{SeekStatus, State};
use crate::color::coding_independent_code_points::TransferCharacteristics;
use crate::subsampling::Subsampling;
use crate::video_frame::{VideoFrame, VideoFramePixels};
use crate::video_frame_metadata::{FramePlaneLayout, VideoFrameMetadata};
use crate::video_frame_pool::create_received_video_frame;
use ak::time::{Duration, MonotonicTime};
use libcore_rust::anonymous_buffer::AnonymousBuffer;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::mpsc::{Receiver, SyncSender, sync_channel};
use std::sync::{Arc, LazyLock};

#[derive(Default)]
pub(super) struct Interpolation {
    pending: Option<Receiver<Option<Arc<VideoFrame>>>>,
    pub(super) midpoint: Option<Arc<VideoFrame>>,
}

impl State {
    pub(super) fn update_interpolation(&mut self, now: MonotonicTime, refresh_hz: f64) -> bool {
        let stop = |state: &mut Self| {
            let redraw = state.interpolation.midpoint.is_some();
            state.interpolation = Interpolation::default();
            redraw
        };
        let (Some(first), Some(second)) = (&self.current_frame, &self.next_frame) else {
            return stop(self);
        };
        if !self.is_ticking()
            || self.input.is_none()
            || self.cached_frames_are_discontinuous
            || self.seek_status != SeekStatus::None
            || self.seek_resolution_is_pending_frame_at_target
            || !eligible(first, second, refresh_hz)
        {
            return stop(self);
        }
        let clock = self.time_reader.time_state(now);
        let elapsed = clock.time - first.timestamp();
        let interval = second.timestamp() - first.timestamp();
        if !clock.is_advancing || elapsed < Duration::zero() || elapsed >= interval {
            return stop(self);
        }
        let halfway = interval.scaled_by(1, 2);
        if self.interpolation.pending.is_none() && elapsed < halfway {
            self.interpolation.pending = submit(first, second);
            return false;
        }
        // Present at the nearest refresh, never instead of the first tick or when too late.
        if self.interpolation.midpoint.is_some()
            || elapsed + Duration::from_seconds_f64(0.5 / refresh_hz) < halfway
            || elapsed > interval.scaled_by(7, 8)
        {
            return false;
        }
        self.interpolation.midpoint = self
            .interpolation
            .pending
            .as_ref()
            .and_then(|rx| rx.try_recv().ok().flatten());
        self.interpolation.midpoint.is_some()
    }
}

fn eligible(a: &VideoFrame, b: &VideoFrame, hz: f64) -> bool {
    let interval = b.timestamp() - a.timestamp();
    let ms = Duration::from_milliseconds;
    let color = a.color_metadata();
    let valid = |frame: &VideoFrame| {
        frame.surface().is_none()
            && frame.alpha_type().is_none()
            && frame.bit_depth() == 8
            && frame.subsampling() == Subsampling::yuv420()
    };
    hz.is_finite()
        && hz >= 47.0
        && (ms(32)..=ms(43)).contains(&interval)
        && hz * interval.to_seconds_f64() >= 1.9
        && (interval - ms(2)..=interval + ms(2)).contains(&a.duration())
        && a.size() == b.size()
        && a.width() >= 32
        && a.height() >= 32
        && a.width().is_multiple_of(2)
        && a.height().is_multiple_of(2)
        && u64::from(a.width()) * u64::from(a.height()) <= 1920 * 1080
        && valid(a)
        && valid(b)
        && color == b.color_metadata()
        && color.mastering_display_color_volume.is_none()
        && color.content_light_level_information.is_none()
        && color.maximum_scene_luminance.is_none()
        && !matches!(
            a.cicp().transfer_characteristics(),
            TransferCharacteristics::SMPTE2084 | TransferCharacteristics::HLG
        )
}

struct Job {
    first: Arc<VideoFrame>,
    second: Arc<VideoFrame>,
    result: SyncSender<Option<Arc<VideoFrame>>>,
}

// At most two jobs process-wide. A seek drops this sink's receiver, so an old
// result cannot reach presentation. The compositor never waits on a worker.
fn submit(first: &Arc<VideoFrame>, second: &Arc<VideoFrame>) -> Option<Receiver<Option<Arc<VideoFrame>>>> {
    static WORKERS: LazyLock<Vec<(SyncSender<Job>, Arc<AtomicBool>)>> = LazyLock::new(|| {
        (0..2)
            .filter_map(|_| {
                let busy = Arc::new(AtomicBool::new(false));
                let running = busy.clone();
                let (tx, rx) = sync_channel::<Job>(1);
                std::thread::Builder::new()
                    .name("Video midpoint".into())
                    .spawn(move || {
                        let mut scratch = Scratch::default();
                        while let Ok(job) = rx.recv() {
                            let frame = scratch.midpoint(&job.first, &job.second);
                            running.store(false, Ordering::Release);
                            let _ = job.result.send(frame);
                        }
                    })
                    .ok()?;
                Some((tx, busy))
            })
            .collect()
    });
    let (result, rx) = sync_channel(1);
    for (sender, busy) in WORKERS.iter() {
        if !busy.swap(true, Ordering::AcqRel) {
            let job = Job {
                first: first.clone(),
                second: second.clone(),
                result,
            };
            if sender.try_send(job).is_ok() {
                return Some(rx);
            }
            busy.store(false, Ordering::Release);
            return None;
        }
    }
    None
}

#[derive(Default)]
struct Scratch {
    a: Vec<u8>,
    b: Vec<u8>,
    out: Vec<u8>,
}

impl Scratch {
    fn midpoint(&mut self, first: &VideoFrame, second: &VideoFrame) -> Option<Arc<VideoFrame>> {
        let layout = first.plane_layout_in_buffer().ok()?;
        // Only copy the checked plane extent. Received buffers can be larger,
        // and may change concurrently, so never borrow their bytes as a slice.
        for (frame, bytes) in [(first, &mut self.a), (second, &mut self.b)] {
            bytes.resize(layout.total_byte_count, 0);
            if let Some(mapping) = frame.storage().pixel_mapping() {
                mapping.copy_to(0, bytes).ok()?;
            } else {
                frame.pixel_buffer()?.map_read_only().ok()?.copy_to(0, bytes).ok()?;
            }
        }
        self.out.resize(layout.total_byte_count, 0);
        self.out.fill(0);
        if !self.render(&layout, first.width() as usize, first.height() as usize) {
            return None;
        }
        let half = (second.timestamp() - first.timestamp()).scaled_by(1, 2);
        let metadata = VideoFrameMetadata {
            timestamp: first.timestamp() + half,
            duration: half,
            size: first.size().to_type(),
            bit_depth: 8,
            subsampling: Subsampling::yuv420(),
            color_metadata: *first.color_metadata(),
            alpha_type: None,
            attached_alpha_bit_depth: None,
        };
        let pixels = VideoFramePixels::SharedMemory(AnonymousBuffer::create_immutable(&self.out).ok()?);
        create_received_video_frame(&metadata, pixels, None, 0, None).ok()
    }

    // Symmetric block search with a displacement penalty. Hold disoccluded
    // blocks at the original frame and discard scene cuts altogether.
    fn render(&mut self, layout: &FramePlaneLayout, width: usize, height: usize) -> bool {
        let mut residual = 0;
        let mut total_samples = 0;
        let mut changed = false;
        for y in (0..height).step_by(16) {
            let rows = (height - y).min(16);
            for x in (0..width).step_by(16) {
                let cols = (width - x).min(16);
                let error = |dx: isize, dy: isize| {
                    let delta = dx + dy * width as isize;
                    let mut sum = dx.unsigned_abs() + dy.unsigned_abs();
                    for row in (y + 1..y + rows).step_by(4) {
                        for col in (x + 1..x + cols).step_by(4) {
                            let i = row * width + col;
                            sum += usize::from(
                                self.a[i.wrapping_add_signed(-delta)].abs_diff(self.b[i.wrapping_add_signed(delta)]),
                            );
                        }
                    }
                    sum
                };
                let (mut best, mut dx, mut dy) = (error(0, 0), 0, 0);
                if best > 16 {
                    let rx = 4.min(x).min(width - x - cols) as isize;
                    let ry = 4.min(y).min(height - y - rows) as isize;
                    for j in (-ry..=ry).step_by(2) {
                        for i in (-rx..=rx).step_by(2) {
                            let score = error(i, j);
                            if score < best {
                                (best, dx, dy) = (score, i, j);
                            }
                        }
                    }
                }
                let samples = cols.div_ceil(4) * rows.div_ceil(4);
                total_samples += samples;
                residual += best;
                if residual > width * height * 2 {
                    return false;
                }
                let hold = best > 24 * samples;
                changed |= !hold && best != 0;
                for (base, scale) in [(0, 1), (layout.u_offset, 2), (layout.v_offset, 2)] {
                    let stride = width / scale;
                    let displacement = dx / scale as isize + dy / scale as isize * stride as isize;
                    let len = cols / scale;
                    for row in y / scale..(y + rows) / scale {
                        let pos = base + row * stride + x / scale;
                        let dst = &mut self.out[pos..pos + len];
                        if hold {
                            dst.copy_from_slice(&self.a[pos..pos + len]);
                            continue;
                        }
                        let from = pos.wrapping_add_signed(-displacement);
                        let to = pos.wrapping_add_signed(displacement);
                        let a = &self.a[from..from + len];
                        let b = &self.b[to..to + len];
                        for i in 0..len {
                            dst[i] = (u16::from(a[i]) + u16::from(b[i])).div_ceil(2) as u8;
                        }
                    }
                }
            }
        }
        changed && residual <= 24 * total_samples
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::gfx::IntSize;
    use crate::invalidate_held_data::InvalidateHeldData;
    use crate::media_time::{MediaTimeProgression, MediaTimeReader, MediaTimeWriter};
    use crate::pipeline_status::PipelineStatus;
    use crate::producers::video_producer::VideoProducer;
    use crate::sinks::displaying_video_sink::DisplayingVideoSink;
    use crate::test_support::ScriptedVideoProducer;
    use crate::video_frame_metadata::frame_plane_layout;

    fn frame(time: i64, offset: usize, cut: bool) -> Arc<VideoFrame> {
        let metadata = VideoFrameMetadata {
            timestamp: Duration::from_milliseconds(time),
            duration: Duration::from_milliseconds(42),
            size: IntSize::new(66, 50),
            bit_depth: 8,
            subsampling: Subsampling::yuv420(),
            color_metadata: Default::default(),
            alpha_type: None,
            attached_alpha_bit_depth: None,
        };
        let layout = frame_plane_layout(metadata.size, 8, metadata.subsampling, false).unwrap();
        let mut pixels = vec![128; layout.total_byte_count];
        pixels[..layout.y_size].fill(if cut { 235 } else { 16 });
        for y in 16..32 {
            let start = y * 66 + 20 + offset;
            pixels[start..start + 8].fill(224);
        }
        create_received_video_frame(
            &metadata,
            VideoFramePixels::SharedMemory(AnonymousBuffer::create_immutable(&pixels).unwrap()),
            None,
            1,
            None,
        )
        .unwrap()
    }

    #[test]
    fn midpoint_moves_detail_and_rejects_cuts() {
        let a = frame(0, 0, false);
        let b = frame(42, 4, false);
        assert!(eligible(&a, &b, 48.));
        assert!(!eligible(&a, &b, 30.));
        assert!(!eligible(&b, &a, 60.));
        let mut scratch = Scratch::default();
        let mid = scratch.midpoint(&a, &b).unwrap();
        assert_eq!(mid.timestamp(), Duration::from_milliseconds(21));
        let mut row = [0; 12];
        mid.storage()
            .pixel_mapping()
            .unwrap()
            .copy_to(20 * 66 + 20, &mut row)
            .unwrap();
        assert_eq!(row, [16, 16, 224, 224, 224, 224, 224, 224, 224, 224, 16, 16]);
        assert!(scratch.midpoint(&a, &frame(42, 4, true)).is_none());
    }

    #[test]
    fn interpolation_is_display_only_and_resets_per_sink() {
        let mut writer = MediaTimeWriter::create().unwrap();
        let now = MonotonicTime::now();
        writer.publish_monotonic_anchor(now, Duration::zero(), 1., MediaTimeProgression::Advancing);
        let start = || {
            let reader = MediaTimeReader::create(writer.duplicate_buffer().unwrap()).unwrap();
            let sink = DisplayingVideoSink::try_create(reader).unwrap();
            let producer = ScriptedVideoProducer::create();
            sink.connect_input(&(producer.clone() as Arc<dyn VideoProducer>))
                .unwrap();
            sink.set_ticking(true);
            producer.append_output(Some(frame(0, 0, false)), PipelineStatus::HaveData, 0);
            producer.append_output(Some(frame(42, 4, false)), PipelineStatus::HaveData, 0);
            assert!(sink.update(now).new_frame_available);
            assert!(!sink.update_interpolation(now, 60.));
            assert_eq!(sink.take_frame_counts().presented, 1);
            assert_eq!(sink.current_frame().unwrap().id(), sink.display_frame().unwrap().id());
            sink
        };
        let a = start();
        let b = start();
        assert!(!a.update_interpolation(now, 0.));
        let half = now + Duration::from_milliseconds(21);
        let deadline = std::time::Instant::now() + std::time::Duration::from_secs(2);
        while !b.update_interpolation(half, 60.) {
            assert!(std::time::Instant::now() < deadline);
            std::thread::yield_now();
        }
        assert!(!a.update_interpolation(half, 60.));
        assert_eq!(a.current_frame().unwrap().id(), a.display_frame().unwrap().id());
        assert_ne!(b.current_frame().unwrap().id(), b.display_frame().unwrap().id());
        assert!(b.take_frame_counts().is_zero());
        assert!(b.update_interpolation(half, 0.));
        assert_eq!(b.current_frame().unwrap().id(), b.display_frame().unwrap().id());
        let c = start();
        c.seek(Duration::from_milliseconds(800), InvalidateHeldData::Yes);
        assert!(!c.update_interpolation(half, 60.));
        assert_eq!(c.current_frame().map(|f| f.id()), c.display_frame().map(|f| f.id()));
    }
}
