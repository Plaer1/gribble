// Microbench for Ladybird issue #5725 fast paths (LibJS).
// Run with: bin/js Libraries/LibJS/bench-array-fastpaths.js
// Each case reports milliseconds; lower is better.

function bench(name, fn, iterations) {
    // Warmup.
    fn();
    fn();
    const start = Date.now();
    for (let i = 0; i < iterations; i++) fn();
    const elapsed = Date.now() - start;
    console.log(`${name}: ${elapsed} ms (${iterations} iterations)`);
}

const N = 100000;

bench("shift-drain", () => {
    const a = new Array(N).fill(1);
    while (a.length > 0) a.shift();
}, 5);

bench("unshift-front", () => {
    let a = [];
    for (let i = 0; i < 2000; i++) a.unshift(i);
}, 20);

bench("unshift-bulk", () => {
    let a = new Array(N).fill(1);
    for (let i = 0; i < 20; i++) a.unshift(1, 2, 3, 4, 5);
}, 5);

bench("push-pop", () => {
    const a = new Array(N).fill(1);
    while (a.length > 0) a.pop();
}, 20);

bench("map", () => {
    const a = new Array(N).fill(1);
    a.map((x) => x + 1);
}, 20);

bench("filter", () => {
    const a = new Array(N).fill(1);
    a.filter((x) => x > 0);
}, 20);

bench("forEach", () => {
    const a = new Array(N).fill(1);
    let sum = 0;
    a.forEach((x) => (sum += x));
}, 20);

bench("reduce", () => {
    const a = new Array(N).fill(1);
    a.reduce((acc, x) => acc + x, 0);
}, 20);

bench("every", () => {
    const a = new Array(N).fill(1);
    a.every((x) => x === 1);
}, 20);

bench("find", () => {
    const a = new Array(N).fill(1);
    a.find((x) => x === 2);
}, 20);

bench("indexOf", () => {
    const a = new Array(N).fill(1);
    a.indexOf(2);
}, 20);

bench("slice", () => {
    const a = new Array(N).fill(1);
    a.slice(0, N);
}, 20);

bench("splice-mid", () => {
    const a = new Array(N).fill(1);
    a.splice(N >> 1, 10, 1, 2, 3);
}, 20);

bench("reverse", () => {
    const a = new Array(N).fill(1);
    a.reverse();
}, 20);

bench("fill", () => {
    const a = new Array(N);
    a.fill(1);
}, 20);
