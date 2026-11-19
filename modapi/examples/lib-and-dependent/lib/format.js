// The library's one helper. No import of the API in here: a plain function, which the library's tests also call
// directly.

/**
 * A count with the right one of two words: count(1, "rupee", "rupees") is "1 rupee", count(3, ...) "3 rupees".
 * @param {number} n
 * @param {string} one
 * @param {string} many
 */
export function count(n, one, many) {
  return `${n} ${Math.abs(n) === 1 ? one : many}`;
}
