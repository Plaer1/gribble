test("length is 1", () => {
    expect(Array.prototype.unshift).toHaveLength(1);
});

describe("normal behavior", () => {
    test("no argument", () => {
        var a = ["hello"];
        expect(a.unshift()).toBe(1);
        expect(a).toEqual(["hello"]);
    });

    test("single argument", () => {
        var a = ["hello"];
        expect(a.unshift("friends")).toBe(2);
        expect(a).toEqual(["friends", "hello"]);
    });

    test("multiple arguments", () => {
        var a = ["friends", "hello"];
        expect(a.unshift(1, 2, 3)).toBe(5);
        expect(a).toEqual([1, 2, 3, "friends", "hello"]);
    });
});

describe("holes", () => {
    test("interior hole moves with the elements", () => {
        const a = [0, , 2];
        expect(a.unshift("x")).toBe(4);
        expect(a.length).toBe(4);
        expect(a[0]).toBe("x");
        expect(a[1]).toBe(0);
        expect(2 in a).toBeFalse();
        expect(a[2]).toBeUndefined();
        expect(a[3]).toBe(2);
    });

    test("leading hole moves with the elements", () => {
        const a = [, 1, 2];
        a.unshift("x");
        expect(a.length).toBe(4);
        expect(a[0]).toBe("x");
        expect(1 in a).toBeFalse();
        expect(a[2]).toBe(1);
        expect(a[3]).toBe(2);
    });

    test("trailing hole moves with the elements", () => {
        const a = [1, 2, ,];
        a.unshift("x");
        expect(a.length).toBe(4);
        expect(a[0]).toBe("x");
        expect(a[1]).toBe(1);
        expect(a[2]).toBe(2);
        expect(3 in a).toBeFalse();
    });

    test("an array of implicit holes keeps its holes", () => {
        const a = new Array(4);
        expect(a.unshift("x")).toBe(5);
        expect(a.length).toBe(5);
        expect(a[0]).toBe("x");
        for (let k = 1; k < 5; ++k) expect(k in a).toBeFalse();
    });

    test("unshift into an empty array", () => {
        const a = [];
        expect(a.unshift(1, 2)).toBe(2);
        expect(a).toEqual([1, 2]);
    });
});

describe("prototype chain", () => {
    test("an indexed property of the prototype fills holes while moving", () => {
        // The generic path reads holes through the prototype, so a hole whose index the prototype answers is moved as
        // a present element. The poisoned prototype is a link of its own to keep %Array.prototype% pristine.
        const prototype = Object.create(Array.prototype);
        prototype[2] = "proto";
        const a = [0, 1, , 3];
        Object.setPrototypeOf(a, prototype);
        expect(a.unshift("x")).toBe(5);
        expect(a[0]).toBe("x");
        expect(a[1]).toBe(0);
        expect(a[2]).toBe(1);
        expect(a[3]).toBe("proto");
        expect(a[4]).toBe(3);
    });

    test("a setter of the prototype runs for the new indices instead of creating own properties", () => {
        const log = [];
        const prototype = Object.create(Array.prototype);
        Object.defineProperty(prototype, 3, {
            set(value) {
                log.push(value);
            },
            configurable: true,
        });
        const a = [1, 2, 3];
        Object.setPrototypeOf(a, prototype);
        expect(a.unshift("x")).toBe(4);
        expect(log).toEqual([3]);
        expect(a.length).toBe(4);
        expect(a[0]).toBe("x");
        expect(3 in a).toBeTrue();
        expect(a[3]).toBeUndefined();
    });
});

describe("accessors", () => {
    test("getters and setters of the moved indices run once each", () => {
        const log = [];
        const a = [1, 2, 3];
        Object.defineProperty(a, 1, {
            get() {
                log.push("get 1");
                return 20;
            },
            set(value) {
                log.push(`set 1 ${value}`);
            },
            configurable: true,
        });
        expect(a.unshift("x")).toBe(4);
        // The move reads the accessor at 1 into 2, then writes the old 0 through the accessor at 1.
        expect(log).toEqual(["get 1", "set 1 1"]);
        expect(a[0]).toBe("x");
        expect(a[2]).toBe(20);
        expect(a[3]).toBe(3);
        // Reading index 1 goes through the getter again.
        expect(a[1]).toBe(20);
        expect(log).toEqual(["get 1", "set 1 1", "get 1"]);
    });
});

test("constructor and @@species are not consulted", () => {
    // Unshift mutates in place and returns a number, so unlike slice and splice it has no species step.
    let reads = 0;
    const a = [1];
    a.constructor = {
        get [Symbol.species]() {
            ++reads;
            return Array;
        },
    };
    expect(a.unshift(0)).toBe(2);
    expect(a).toEqual([0, 1]);
    expect(reads).toBe(0);
});

test("throws if the array length is not writable", () => {
    const a = [1, 2];
    Object.defineProperty(a, "length", { writable: false });

    expect(() => {
        a.unshift(0);
    }).toThrow(TypeError);
    expect(a[0]).toBe(1);
    expect(a.length).toBe(2);

    // Even without arguments the final length set throws.
    expect(() => {
        a.unshift();
    }).toThrow(TypeError);
});

test("throws if the array is not extensible", () => {
    const a = [1, 2];
    Object.preventExtensions(a);

    expect(() => {
        a.unshift(0);
    }).toThrow(TypeError);
    expect(a.length).toBe(2);

    expect(() => {
        [].unshift.call(Object.preventExtensions([]), 0);
    }).toThrow(TypeError);
});

test("agrees with the per-element reference on random arrays with holes", () => {
    // The spec's steps, so the fast path and the generic path must produce the same array.
    function referenceUnshift(array, items) {
        const length = array.length;
        for (let k = length; k > 0; --k) {
            const from = k - 1;
            const to = k + items.length - 1;
            if (from in array) {
                array[to] = array[from];
            } else {
                delete array[to];
            }
        }
        for (let j = 0; j < items.length; ++j) array[j] = items[j];
        array.length = length + items.length;
        return length + items.length;
    }

    let seed = 42;
    const random = () => {
        seed = (seed * 1103515245 + 12345) % 2147483648;
        return seed / 2147483648;
    };

    for (let round = 0; round < 200; ++round) {
        const length = Math.floor(random() * 8);
        const a = new Array(length);
        const b = new Array(length);
        for (let k = 0; k < length; ++k) {
            if (random() < 0.7) {
                a[k] = k;
                b[k] = k;
            }
        }
        const items = [];
        const itemCount = Math.floor(random() * 4);
        for (let j = 0; j < itemCount; ++j) items.push(`item${j}`);

        const result = a.unshift(...items);
        expect(result).toBe(referenceUnshift(b, items));
        expect(a.length).toBe(b.length);
        for (let k = 0; k < b.length; ++k) {
            expect(k in a).toBe(k in b);
            expect(a[k]).toBe(b[k]);
        }
    }
});
