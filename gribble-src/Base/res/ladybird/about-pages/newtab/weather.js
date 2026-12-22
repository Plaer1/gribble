/* SPDX-License-Identifier: BSD-2-Clause
 * A user-selected Open-Meteo weather card for the Ladybird dashboard.
 * Network requests begin only after an explicit city search or when a chosen
 * location's card is enabled and visible. No location permission is requested.
 */

const GEOCODING_ENDPOINT = 'https://geocoding-api.open-meteo.com/v1/search';
const FORECAST_ENDPOINT = 'https://api.open-meteo.com/v1/forecast';
const MAX_RESPONSE_BYTES = 64 * 1024;
const CACHE_TTL_MS = 10 * 60 * 1000;
const CACHE_CAPACITY = 8;
const REQUEST_TIMEOUT_MS = 15_000;
const MAX_LOCATION_BYTES = 128;

function boundedText(value, maximumBytes = MAX_LOCATION_BYTES) {
  if (typeof value !== 'string') return '';
  const cleaned = value.replace(/[\u0000-\u001f\u007f]/g, '').trim();
  const encoder = new TextEncoder();
  let result = '';
  let bytes = 0;
  for (const character of cleaned) {
    const length = encoder.encode(character).byteLength;
    if (bytes + length > maximumBytes) break;
    result += character;
    bytes += length;
  }
  return result;
}

function finiteCoordinate(value, minimum, maximum) {
  return typeof value === 'number' && Number.isFinite(value) && value >= minimum && value <= maximum;
}

function cleanLocation(value) {
  if (!value || typeof value !== 'object'
    || !boundedText(value.name, 160)
    || !finiteCoordinate(value.latitude, -90, 90)
    || !finiteCoordinate(value.longitude, -180, 180)) return null;
  const location = {
    name: boundedText(value.name, 160),
    latitude: value.latitude,
    longitude: value.longitude,
  };
  for (const key of ['id', 'admin1', 'country', 'countryCode']) {
    if (value[key] != null) {
      const text = boundedText(value[key], key === 'id' ? 128 : 96);
      if (text) location[key] = text;
    }
  }
  return location;
}

function readPreferences(value = {}) {
  const unit = value.temperatureUnit === 'fahrenheit' ? 'fahrenheit' : 'celsius';
  return { location: cleanLocation(value.location), temperatureUnit: unit };
}

async function readBoundedJSON(response) {
  if (!response.ok) throw new Error(uiText`Weather service returned ${response.status}.`);
  const declaredLength = Number(response.headers?.get('content-length'));
  if (Number.isFinite(declaredLength) && declaredLength > MAX_RESPONSE_BYTES)
    throw new Error(uiText('Weather response was too large.'));
  if (!response.body?.getReader) throw new Error(uiText('Weather response streaming is unavailable.'));
  const reader = response.body.getReader();
  const chunks = [];
  let total = 0;
  try {
    for (;;) {
      const { done, value } = await reader.read();
      if (done) break;
      total += value.byteLength;
      if (total > MAX_RESPONSE_BYTES) {
        await reader.cancel();
        throw new Error(uiText('Weather response was too large.'));
      }
      chunks.push(value);
    }
  } finally {
    reader.releaseLock();
  }
  const bytes = new Uint8Array(total);
  let offset = 0;
  for (const chunk of chunks) { bytes.set(chunk, offset); offset += chunk.byteLength; }
  return JSON.parse(new TextDecoder().decode(bytes));
}

function describeCode(code) {
  if (code === 0) return uiText('Clear');
  if ([1, 2].includes(code)) return uiText('Mostly clear');
  if (code === 3) return uiText('Overcast');
  if ([45, 48].includes(code)) return uiText('Fog');
  if ([51, 53, 55, 56, 57].includes(code)) return uiText('Drizzle');
  if ([61, 63, 65, 66, 67, 80, 81, 82].includes(code)) return uiText('Rain');
  if ([71, 73, 75, 77, 85, 86].includes(code)) return uiText('Snow');
  if ([95, 96, 99].includes(code)) return uiText('Thunderstorms');
  return uiText('Current conditions');
}

function normalizeForecast(data) {
  const current = data?.current;
  const daily = data?.daily;
  if (!current || !daily || !Array.isArray(daily.time)
    || !Array.isArray(daily.weather_code)
    || !Array.isArray(daily.temperature_2m_min)
    || !Array.isArray(daily.temperature_2m_max)) return null;
  const currentFields = ['temperature_2m', 'apparent_temperature', 'weather_code', 'wind_speed_10m'];
  if (!currentFields.every(field => typeof current[field] === 'number' && Number.isFinite(current[field]))) return null;
  const count = daily.time.length;
  if (count < 1 || count > 3
    || daily.weather_code.length !== count
    || daily.temperature_2m_min.length !== count
    || daily.temperature_2m_max.length !== count) return null;
  for (let index = 0; index < count; index++) {
    if (typeof daily.time[index] !== 'string' || !/^\d{4}-\d{2}-\d{2}$/.test(daily.time[index])
      || !Number.isFinite(Date.parse(`${daily.time[index]}T12:00:00Z`))
      || typeof daily.weather_code[index] !== 'number' || !Number.isFinite(daily.weather_code[index])
      || typeof daily.temperature_2m_min[index] !== 'number' || !Number.isFinite(daily.temperature_2m_min[index])
      || typeof daily.temperature_2m_max[index] !== 'number' || !Number.isFinite(daily.temperature_2m_max[index])) return null;
  }
  return {
    current: Object.fromEntries(currentFields.map(field => [field, current[field]])),
    daily: {
      time: daily.time.slice(0, 3),
      weather_code: daily.weather_code.slice(0, 3),
      temperature_2m_min: daily.temperature_2m_min.slice(0, 3),
      temperature_2m_max: daily.temperature_2m_max.slice(0, 3),
    },
  };
}

function cacheKey(location, unit) {
  return `${location.latitude.toFixed(3)},${location.longitude.toFixed(3)}:${unit}`;
}

function formatTemperature(value, unit) {
  if (!Number.isFinite(value)) return '—';
  return `${Math.round(value)}°${unit === 'fahrenheit' ? 'F' : 'C'}`;
}

export function createWeatherWidget({ root, preferences, enabled, onPreferencesChange = () => {}, fetchImpl = globalThis.fetch } = {}) {
  if (!root || typeof root.replaceChildren !== 'function' || typeof fetchImpl !== 'function')
    throw new TypeError(uiText('A weather widget root and fetch implementation are required.'));
  const documentObject = root.ownerDocument;
  const cache = new Map();
  let current = readPreferences(preferences);
  let isEnabled = enabled === true;
  let visible = true;
  let disposed = false;
  let generation = 0;
  let activeController = null;
  let activeTimeout = null;
  let forecast = null;

  const heading = documentObject.createElement('h2');
  heading.className = 'dashboard-weather-title';
  heading.textContent = uiText('Weather');
  const locationLabel = documentObject.createElement('p');
  locationLabel.className = 'dashboard-weather-location';
  const status = documentObject.createElement('p');
  status.className = 'dashboard-weather-status';
  status.setAttribute('role', 'status');
  const searchForm = documentObject.createElement('form');
  searchForm.className = 'dashboard-weather-search';
  const searchInput = documentObject.createElement('input');
  searchInput.type = 'search';
  searchInput.maxLength = 100;
  searchInput.autocomplete = 'off';
  searchInput.placeholder = uiText('Choose a city');
  searchInput.setAttribute('aria-label', uiText('Search for a city'));
  const searchButton = documentObject.createElement('button');
  searchButton.type = 'submit';
  searchButton.textContent = uiText('Search');
  const resultList = documentObject.createElement('div');
  resultList.className = 'dashboard-weather-results';
  const unitButton = documentObject.createElement('button');
  unitButton.type = 'button';
  unitButton.className = 'dashboard-weather-unit';
  unitButton.addEventListener('click', () => {
    current = { ...current, temperatureUnit: current.temperatureUnit === 'celsius' ? 'fahrenheit' : 'celsius' };
    onPreferencesChange({ ...current });
    forecast = null;
    render();
    refreshForecast();
  });
  const currentConditions = documentObject.createElement('div');
  currentConditions.className = 'dashboard-weather-current';
  const days = documentObject.createElement('ol');
  days.className = 'dashboard-weather-days';
  const credit = documentObject.createElement('a');
  credit.href = 'https://open-meteo.com/';
  credit.target = '_blank';
  credit.rel = 'noopener noreferrer';
  credit.textContent = uiText('Weather data by Open-Meteo');
  searchForm.append(searchInput, searchButton);
  root.replaceChildren(heading, locationLabel, unitButton, currentConditions, days, searchForm, resultList, status, credit);

  function abortRequest() {
    generation++;
    if (activeTimeout !== null) clearTimeout(activeTimeout);
    activeTimeout = null;
    activeController?.abort();
    activeController = null;
  }

  function beginRequest() {
    activeController = new AbortController();
    const controller = activeController;
    activeTimeout = setTimeout(() => {
      const timeout = new Error(uiText('Weather request timed out.'));
      timeout.name = 'TimeoutError';
      controller.abort(timeout);
    }, REQUEST_TIMEOUT_MS);
    return controller;
  }

  function finishRequest(requestGeneration, controller) {
    if (requestGeneration !== generation || activeController !== controller) return;
    if (activeTimeout !== null) clearTimeout(activeTimeout);
    activeTimeout = null;
    activeController = null;
  }

  function setStatus(message, isError = false) {
    status.textContent = message;
    status.dataset.state = isError ? 'error' : 'info';
  }

  function render() {
    if (disposed) return;
    const place = current.location;
    locationLabel.textContent = place
      ? [place.name, place.admin1, place.country].filter(Boolean).join(', ')
      : uiText('Choose a city to see local weather.');
    unitButton.hidden = !place;
    unitButton.textContent = current.temperatureUnit === 'celsius' ? uiText('°C · switch to °F') : uiText('°F · switch to °C');
    searchForm.hidden = !isEnabled;
    resultList.hidden = !isEnabled;
    currentConditions.replaceChildren();
    days.replaceChildren();
    if (forecast && place) {
      const currentData = forecast.current;
      const summary = documentObject.createElement('p');
      summary.className = 'dashboard-weather-summary';
      summary.textContent = `${formatTemperature(currentData.temperature_2m, current.temperatureUnit)} · ${describeCode(currentData.weather_code)}`;
      const detail = documentObject.createElement('p');
      detail.textContent = uiText`Feels like ${formatTemperature(currentData.apparent_temperature, current.temperatureUnit)} · Wind ${Number.isFinite(currentData.wind_speed_10m) ? Math.round(currentData.wind_speed_10m) : "—"} km/h`;
      currentConditions.append(summary, detail);
      const daily = forecast.daily;
      for (let index = 0; index < Math.min(3, daily.time.length); index++) {
        const item = documentObject.createElement('li');
        const date = new Date(`${daily.time[index]}T12:00:00Z`);
        const dayName = new Intl.DateTimeFormat(uiText.locale, { weekday: 'short', timeZone: 'UTC' }).format(date);
        item.textContent = `${dayName}: ${formatTemperature(daily.temperature_2m_min[index], current.temperatureUnit)}–${formatTemperature(daily.temperature_2m_max[index], current.temperatureUnit)} · ${describeCode(daily.weather_code[index])}`;
        days.append(item);
      }
    }
  }

  async function searchCities(query) {
    abortRequest();
    const name = boundedText(query, MAX_LOCATION_BYTES);
    if (name.length < 2) {
      setStatus(uiText('Enter at least two characters.'), true);
      return;
    }
    const requestGeneration = generation;
    const controller = beginRequest();
    setStatus(uiText('Searching…'));
    resultList.replaceChildren();
    try {
      const url = new URL(GEOCODING_ENDPOINT);
      url.search = new URLSearchParams({ name, count: '6', language: 'en', format: 'json' }).toString();
      const data = await readBoundedJSON(await fetchImpl(url, { signal: controller.signal, mode: 'cors', credentials: 'omit', referrerPolicy: 'no-referrer' }));
      if (disposed || requestGeneration !== generation) return;
      const results = Array.isArray(data.results) ? data.results.slice(0, 6) : [];
      for (const result of results) {
        const location = cleanLocation({
          id: result.id == null ? null : String(result.id), name: result.name,
          latitude: result.latitude, longitude: result.longitude,
          admin1: result.admin1, country: result.country, countryCode: result.country_code,
        });
        if (!location) continue;
        const choice = documentObject.createElement('button');
        choice.type = 'button';
        choice.textContent = [location.name, location.admin1, location.country].filter(Boolean).join(', ');
        choice.addEventListener('click', () => {
          abortRequest();
          current = { ...current, location };
          forecast = null;
          onPreferencesChange({ ...current, location: { ...location } });
          resultList.replaceChildren();
          setStatus('');
          render();
          refreshForecast();
        });
        resultList.append(choice);
      }
      setStatus(results.length ? uiText('Choose a matching city.') : uiText('No matching cities were found.'));
    } catch (error) {
      if (error?.name !== 'AbortError' && requestGeneration === generation)
        setStatus(error?.name === 'TimeoutError' ? uiText('City search timed out. Try again.') : uiText('City search is unavailable. Check your connection and try again.'), true);
    } finally {
      finishRequest(requestGeneration, controller);
    }
  }

  async function refreshForecast() {
    const place = current.location;
    if (disposed || !isEnabled || !visible || !place) return;
    abortRequest();
    const key = cacheKey(place, current.temperatureUnit);
    const cached = cache.get(key);
    if (cached && Date.now() - cached.savedAt < CACHE_TTL_MS) {
      forecast = cached.value;
      setStatus('');
      render();
      return;
    }
    const requestGeneration = generation;
    const controller = beginRequest();
    setStatus(uiText('Loading forecast…'));
    try {
      const url = new URL(FORECAST_ENDPOINT);
      url.search = new URLSearchParams({
        latitude: String(place.latitude), longitude: String(place.longitude),
        current: 'temperature_2m,apparent_temperature,weather_code,wind_speed_10m',
        daily: 'weather_code,temperature_2m_min,temperature_2m_max',
        forecast_days: '3', timezone: 'auto', temperature_unit: current.temperatureUnit,
      }).toString();
      const data = await readBoundedJSON(await fetchImpl(url, { signal: controller.signal, mode: 'cors', credentials: 'omit', referrerPolicy: 'no-referrer' }));
      if (disposed || requestGeneration !== generation || !visible || !isEnabled) return;
      const normalized = normalizeForecast(data);
      if (!normalized) throw new Error(uiText('Incomplete forecast.'));
      forecast = normalized;
      cache.delete(key);
      cache.set(key, { savedAt: Date.now(), value: normalized });
      while (cache.size > CACHE_CAPACITY) cache.delete(cache.keys().next().value);
      setStatus('');
      render();
    } catch (error) {
      if (error?.name !== 'AbortError' && requestGeneration === generation)
        setStatus(error?.name === 'TimeoutError' ? uiText('Weather request timed out. Try again later.') : uiText('Weather is unavailable right now. Try again later.'), true);
    } finally {
      finishRequest(requestGeneration, controller);
    }
  }

  searchForm.addEventListener('submit', event => {
    event.preventDefault();
    searchCities(searchInput.value);
  });

  render();
  if (isEnabled && current.location && visible) refreshForecast();
  return {
    updatePreferences(next) {
      current = readPreferences(next);
      forecast = null;
      abortRequest();
      render();
      refreshForecast();
    },
    setEnabled(value) {
      isEnabled = value === true;
      if (!isEnabled) abortRequest();
      render();
      refreshForecast();
    },
    setVisible(value) {
      visible = value === true;
      if (!visible) abortRequest();
      render();
      refreshForecast();
    },
    dispose() {
      disposed = true;
      abortRequest();
      cache.clear();
      root.replaceChildren();
    },
  };
}
