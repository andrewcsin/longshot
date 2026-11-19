// Built from src/format.ts by longshot-mod build (typescript 6.0.3). Do not edit: change the source and build again.
// The library's one helper. No import of the API in here: a plain function, which the library's tests also call
// directly.
/** A count with the right one of two words: count(1, "rupee", "rupees") is "1 rupee", count(3, ...) "3 rupees". */
export function count(n, one, many) {
    return `${n} ${Math.abs(n) === 1 ? one : many}`;
}
