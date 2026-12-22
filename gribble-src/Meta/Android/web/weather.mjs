import '../../../Base/res/ladybird/about-pages/localization.js';
import { createWeatherWidget } from '../../../Base/res/ladybird/about-pages/newtab/weather.js';

window.addEventListener('message', event => {
    if (!event.ports.length) return;
    const port = event.ports[0];
    const root = document.getElementById('weather');
    const send = data => port.postMessage(JSON.stringify(data));
    const widget = createWeatherWidget({
        root,
        preferences: JSON.parse(event.data),
        enabled: false,
        onPreferencesChange: preferences => send({ preferences })
    });
    root.querySelector('a').addEventListener('click', e => {
        e.preventDefault();
        send({ credit: true });
    });
    const observer = new ResizeObserver(() => send({ height: Math.ceil(root.getBoundingClientRect().height) }));
    observer.observe(root);
    port.onmessage = ({ data }) => widget.setEnabled(data === 'visible');
    window.addEventListener('pagehide', () => {
        observer.disconnect();
        widget.dispose();
        port.close();
    }, { once: true });
}, { once: true });
