// A map file for the tests: the native mod's test fixture (containers.rs `map_file`), in either byte order. A BYML
// with a root dictionary {Actors: [ {Gyaml, Hash} ]}, one actor of the kind `gyaml` and the 64-bit id `id` (16 hex
// digits); `hash: "u32"` gives it a 32-bit Hash instead (the low 8 digits). Nothing in it is the game's.

/** How a fixture is written: its byte order, and its Hash's width. */
export interface MapFileOptions {
  be?: boolean;
  hash?: "u64" | "u32";
}

export function mapFile(gyaml: string, id: string, { be = false, hash = "u64" }: MapFileOptions = {}): Uint8Array {
  const d = new Uint8Array(0x100);
  const put = (o: number, v: number) => {
    for (let i = 0; i < 4; i++)
      d[o + (be ? 3 - i : i)] = Math.floor(v / 2 ** (8 * i)) & 0xff;
  };
  const put3 = (o: number, v: number) => {
    for (let i = 0; i < 3; i++)
      d[o + (be ? 2 - i : i)] = (v >> (8 * i)) & 0xff;
  };
  const text = (o: number, s: string) => {
    for (let i = 0; i < s.length; i++)
      d[o + i] = s.charCodeAt(i);
  };
  text(0, be ? "BY" : "YB");
  // the key table at 0x10: "Actors", "Gyaml", "Hash"
  put(4, 0x10);
  put(8, 0x40);
  put(12, 0x60);
  d[0x10] = 0xc2;
  put3(0x11, 3);
  put(0x14, 0x10);
  put(0x18, 0x17);
  put(0x1c, 0x1d);
  text(0x20, "Actors\0Gyaml\0Hash\0");
  // the string table at 0x40: the gyaml
  d[0x40] = 0xc2;
  put3(0x41, 1);
  put(0x44, 8);
  text(0x48, gyaml);
  // the root at 0x60: {Actors: the list at 0x70}
  d[0x60] = 0xc1;
  put3(0x61, 1);
  put3(0x64, 0);
  d[0x67] = 0xc0;
  put(0x68, 0x70);
  // the list at 0x70: one dictionary, at 0x80
  d[0x70] = 0xc0;
  put3(0x71, 1);
  d[0x74] = 0xc1;
  put(0x78, 0x80);
  // the actor at 0x80: {Gyaml: string 0, Hash: the id}
  d[0x80] = 0xc1;
  put3(0x81, 2);
  put3(0x84, 1);
  d[0x87] = 0xa0;
  put(0x88, 0);
  put3(0x8c, 2);
  const hi = parseInt(id.slice(0, 8), 16), lo = parseInt(id.slice(8), 16);
  if (hash === "u32") {
    d[0x8f] = 0xd3;
    put(0x90, lo);
  } else {
    d[0x8f] = 0xd5;
    put(0x90, 0xa0);
    put(0xa0, be ? hi : lo);
    put(0xa4, be ? lo : hi);
  }
  return d;
}
