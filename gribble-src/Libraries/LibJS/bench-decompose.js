// Decomposition of the per-element cost of Array.prototype.map.
function bench(name, fn, iterations) {
    fn();
    fn();
    const start = Date.now();
    for (let i = 0; i < iterations; i++) fn();
    const elapsed = Date.now() - start;
    console.log(`${name}: ${elapsed} ms (${iterations} iterations)`);
}

const N = 100000;
const cb = (x) => x + 1;

bench("map-builtin", () => {
    const a = new Array(N).fill(1);
    a.map(cb);
}, 30);

bench("manual-loop-generic-access", () => {
    const a = new Array(N).fill(1);
    const r = new Array(N);
    let to = 0;
    for (let k = 0; k < N; ++k) {
        if (k in a) {
            const v = a[k];
            r[to++] = cb(v);
        }
    }
}, 30);

bench("manual-loop-no-access", () => {
    const r = new Array(N);
    for (let k = 0; k < N; ++k) {
        r[k] = cb(1);
    }
}, 30);

bench("manual-loop-in-only", () => {
    const a = new Array(N).fill(1);
    let count = 0;
    for (let k = 0; k < N; ++k) {
        if (k in a) count++;
    }
}, 30);

bench("manual-loop-get-only", () => {
    const a = new Array(N).fill(1);
    let sum = 0;
    for (let k = 0; k < N; ++k) {
        sum += a[k];
    }
}, 30);
