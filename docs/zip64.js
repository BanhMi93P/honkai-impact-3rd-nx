/* zip64.js -- Zero-dependency ZIP + ZIP64 reader & streaming STORED ZIP writer.
 * Handles >4 GB archives (e.g. 29.19 GB bh3-2023-resources(1).zip) directly via
 * File.slice() without buffering whole files into RAM.
 * Author: Banh Mi (https://github.com/BanhMi93P)
 */

const SIG_EOCD = 0x06054b50;
const SIG_ZIP64_LOCATOR = 0x07064b50;
const SIG_ZIP64_EOCD = 0x06064b50;
const SIG_CD = 0x02014b50;
const SIG_LFH = 0x04034b50;

const utf8Decoder = new TextDecoder('utf-8');
const utf8Encoder = new TextEncoder();

const CRC32_TABLE = new Uint32Array(256);
for (let i = 0; i < 256; i++) {
  let c = i;
  for (let k = 0; k < 8; k++) {
    c = (c & 1) ? (0xedb88320 ^ (c >>> 1)) : (c >>> 1);
  }
  CRC32_TABLE[i] = c >>> 0;
}

export function crc32Update(crc, u8) {
  let c = crc >>> 0;
  for (let i = 0; i < u8.length; i++) {
    c = CRC32_TABLE[(c ^ u8[i]) & 0xff] ^ (c >>> 8);
  }
  return c >>> 0;
}

export function crc32(u8) {
  return (crc32Update(0xffffffff, u8) ^ 0xffffffff) >>> 0;
}

async function readSlice(fileLike, start, end) {
  const buf = await fileLike.slice(start, end).arrayBuffer();
  return new Uint8Array(buf);
}

function readU64(dv, offset) {
  const v = dv.getBigUint64(offset, true);
  if (v > BigInt(Number.MAX_SAFE_INTEGER)) {
    throw new Error(`ZIP64 field exceeds safe integer range: ${v}`);
  }
  return Number(v);
}

/**
 * Parse ZIP or ZIP64 Central Directory from any File / Blob / File-like object
 * implementing .size and .slice(start, end) -> { arrayBuffer() }.
 */
export async function parseZip64(fileLike) {
  const fileSize = Number(fileLike.size);
  if (!Number.isFinite(fileSize) || fileSize < 22) {
    throw new Error('File is too small to be a valid ZIP archive.');
  }

  const tailLen = Math.min(fileSize, 65557);
  const tailStart = fileSize - tailLen;
  const tail = await readSlice(fileLike, tailStart, fileSize);
  const tdv = new DataView(tail.buffer, tail.byteOffset, tail.byteLength);

  let eocdPos = -1;
  for (let i = tail.length - 22; i >= 0; i--) {
    if (tdv.getUint32(i, true) === SIG_EOCD) {
      const commentLen = tdv.getUint16(i + 20, true);
      if (i + 22 + commentLen === tail.length) {
        eocdPos = i;
        break;
      }
    }
  }
  if (eocdPos < 0) {
    throw new Error('ZIP End-of-Central-Directory (EOCD) not found.');
  }

  let cdEntries = tdv.getUint16(eocdPos + 10, true);
  let cdSize = tdv.getUint32(eocdPos + 12, true);
  let cdOffset = tdv.getUint32(eocdPos + 16, true);
  let isZip64 = false;

  if (cdEntries === 0xffff || cdSize === 0xffffffff || cdOffset === 0xffffffff) {
    const locOffset = tailStart + eocdPos - 20;
    if (locOffset < 0) {
      throw new Error('ZIP64 EOCD Locator out of bounds.');
    }
    const loc = await readSlice(fileLike, locOffset, locOffset + 20);
    const ldv = new DataView(loc.buffer, loc.byteOffset, loc.byteLength);
    if (ldv.getUint32(0, true) !== SIG_ZIP64_LOCATOR) {
      throw new Error('ZIP64 EOCD Locator signature missing.');
    }
    const z64Off = readU64(ldv, 8);
    const z64 = await readSlice(fileLike, z64Off, z64Off + 56);
    const zdv = new DataView(z64.buffer, z64.byteOffset, z64.byteLength);
    if (zdv.getUint32(0, true) !== SIG_ZIP64_EOCD) {
      throw new Error('ZIP64 EOCD signature missing.');
    }
    cdEntries = readU64(zdv, 32);
    cdSize = readU64(zdv, 40);
    cdOffset = readU64(zdv, 48);
    isZip64 = true;
  }

  if (cdOffset + cdSize > fileSize) {
    throw new Error(`Central Directory exceeds file size (${cdOffset} + ${cdSize} > ${fileSize}).`);
  }

  const cd = await readSlice(fileLike, cdOffset, cdOffset + cdSize);
  const cdv = new DataView(cd.buffer, cd.byteOffset, cd.byteLength);

  const entries = [];
  let p = 0;
  for (let idx = 0; idx < cdEntries && p + 46 <= cd.length; idx++) {
    if (cdv.getUint32(p, true) !== SIG_CD) {
      throw new Error(`Corrupt Central Directory signature at entry #${idx} (offset ${p}).`);
    }
    const flags = cdv.getUint16(p + 8, true);
    const method = cdv.getUint16(p + 10, true);
    const crc = cdv.getUint32(p + 16, true);
    let compSize = cdv.getUint32(p + 20, true);
    let uncompSize = cdv.getUint32(p + 24, true);
    const nameLen = cdv.getUint16(p + 28, true);
    const extraLen = cdv.getUint16(p + 30, true);
    const commentLen = cdv.getUint16(p + 32, true);
    let localOffset = cdv.getUint32(p + 42, true);

    const nameBytes = cd.subarray(p + 46, p + 46 + nameLen);
    const name = utf8Decoder.decode(nameBytes);

    const extraStart = p + 46 + nameLen;
    const extraEnd = extraStart + extraLen;
    if (uncompSize === 0xffffffff || compSize === 0xffffffff || localOffset === 0xffffffff) {
      let ep = extraStart;
      while (ep + 4 <= extraEnd) {
        const headerId = cdv.getUint16(ep, true);
        const dataSize = cdv.getUint16(ep + 2, true);
        ep += 4;
        if (headerId === 0x0001 && ep + dataSize <= extraEnd) {
          let z = ep;
          if (uncompSize === 0xffffffff && z + 8 <= ep + dataSize) {
            uncompSize = readU64(cdv, z);
            z += 8;
          }
          if (compSize === 0xffffffff && z + 8 <= ep + dataSize) {
            compSize = readU64(cdv, z);
            z += 8;
          }
          if (localOffset === 0xffffffff && z + 8 <= ep + dataSize) {
            localOffset = readU64(cdv, z);
            z += 8;
          }
          break;
        }
        ep += dataSize;
      }
    }

    entries.push({
      name,
      flags,
      method,
      crc,
      compSize,
      uncompSize,
      localOffset,
    });
    p = extraEnd + commentLen;
  }

  return { isZip64, entries, entryCount: entries.length };
}

export async function getEntryDataOffset(fileLike, entry) {
  const hdr = await readSlice(fileLike, entry.localOffset, entry.localOffset + 30);
  const hdv = new DataView(hdr.buffer, hdr.byteOffset, hdr.byteLength);
  if (hdv.getUint32(0, true) !== SIG_LFH) {
    throw new Error(`Invalid local header signature for "${entry.name}" at ${entry.localOffset}`);
  }
  const nameLen = hdv.getUint16(26, true);
  const extraLen = hdv.getUint16(28, true);
  return entry.localOffset + 30 + nameLen + extraLen;
}

/**
 * Read a small/medium entry into a Uint8Array (supports STORED & DEFLATE).
 */
export async function readEntryBytes(fileLike, entry) {
  const dataOff = await getEntryDataOffset(fileLike, entry);
  const raw = await readSlice(fileLike, dataOff, dataOff + entry.compSize);
  if (entry.method === 0) {
    return raw;
  }
  if (entry.method === 8) {
    if (typeof DecompressionStream === 'undefined') {
      throw new Error('Browser does not support DecompressionStream("deflate-raw").');
    }
    const ds = new DecompressionStream('deflate-raw');
    const writer = ds.writable.getWriter();
    writer.write(raw);
    writer.close();
    const outBuf = await new Response(ds.readable).arrayBuffer();
    return new Uint8Array(outBuf);
  }
  throw new Error(`Unsupported ZIP compression method ${entry.method} for "${entry.name}".`);
}

/**
 * Stream an entry directly into a FileSystemWritableFileStream (or any writable
 * with async write(chunk)) without holding the entire file in RAM.
 */
export async function streamEntryToWritable(fileLike, entry, writable, opts = {}) {
  const chunkSize = opts.chunkSize || (4 * 1024 * 1024);
  const onProgress = opts.onProgress || null;
  const signal = opts.signal || null;

  const dataOff = await getEntryDataOffset(fileLike, entry);
  const compEnd = dataOff + entry.compSize;

  if (entry.method === 0) {
    let written = 0;
    for (let pos = dataOff; pos < compEnd; pos += chunkSize) {
      if (signal && signal.aborted) throw new DOMException('Cancelled', 'AbortError');
      const end = Math.min(pos + chunkSize, compEnd);
      const u8 = await readSlice(fileLike, pos, end);
      await writable.write(u8);
      written += u8.byteLength;
      if (onProgress) onProgress(u8.byteLength, written);
    }
    return written;
  }

  if (entry.method === 8) {
    if (typeof DecompressionStream === 'undefined') {
      throw new Error('Browser does not support DecompressionStream("deflate-raw").');
    }
    const srcStream = fileLike.slice(dataOff, compEnd).stream();
    const inflated = srcStream.pipeThrough(new DecompressionStream('deflate-raw'));
    const reader = inflated.getReader();
    let written = 0;
    try {
      while (true) {
        if (signal && signal.aborted) throw new DOMException('Cancelled', 'AbortError');
        const { done, value } = await reader.read();
        if (done) break;
        await writable.write(value);
        written += value.byteLength;
        if (onProgress) onProgress(value.byteLength, written);
      }
    } finally {
      reader.releaseLock();
    }
    return written;
  }

  throw new Error(`Unsupported ZIP compression method ${entry.method} for "${entry.name}".`);
}

/**
 * Streaming pure-STORED ZIP writer (builds base.apk directly onto SD card for
 * O(1) zero-overhead apkfs.c lookups on Nintendo Switch).
 */
export class StoredZipWriter {
  constructor(writable) {
    this.writable = writable;
    this.offset = 0;
    this.records = [];
  }

  async addEntry(name, dataBytes) {
    const nameBytes = utf8Encoder.encode(name);
    const size = dataBytes.byteLength;
    const checksum = crc32(dataBytes);
    const localOffset = this.offset;

    const lfh = new Uint8Array(30 + nameBytes.byteLength);
    const ldv = new DataView(lfh.buffer);
    ldv.setUint32(0, SIG_LFH, true);
    ldv.setUint16(4, 20, true);       // version needed
    ldv.setUint16(6, 0x0800, true);   // UTF-8 flag
    ldv.setUint16(8, 0, true);        // STORED
    ldv.setUint16(10, 0, true);       // mod time
    ldv.setUint16(12, 0x5421, true);  // mod date (2022-01-01)
    ldv.setUint32(14, checksum, true);
    ldv.setUint32(18, size, true);
    ldv.setUint32(22, size, true);
    ldv.setUint16(26, nameBytes.byteLength, true);
    ldv.setUint16(28, 0, true);
    lfh.set(nameBytes, 30);

    await this.writable.write(lfh);
    await this.writable.write(dataBytes);
    this.offset += lfh.byteLength + size;

    this.records.push({ nameBytes, size, checksum, localOffset });
  }

  async finish() {
    const cdOffset = this.offset;
    let cdSize = 0;
    for (const r of this.records) {
      const cd = new Uint8Array(46 + r.nameBytes.byteLength);
      const cdv = new DataView(cd.buffer);
      cdv.setUint32(0, SIG_CD, true);
      cdv.setUint16(4, 20, true);       // version made by
      cdv.setUint16(6, 20, true);       // version needed
      cdv.setUint16(8, 0x0800, true);   // UTF-8 flag
      cdv.setUint16(10, 0, true);       // STORED
      cdv.setUint16(12, 0, true);
      cdv.setUint16(14, 0x5421, true);
      cdv.setUint32(16, r.checksum, true);
      cdv.setUint32(20, r.size, true);
      cdv.setUint32(24, r.size, true);
      cdv.setUint16(28, r.nameBytes.byteLength, true);
      cdv.setUint16(30, 0, true);       // extra len
      cdv.setUint16(32, 0, true);       // comment len
      cdv.setUint16(34, 0, true);       // disk number
      cdv.setUint16(36, 0, true);       // internal attrs
      cdv.setUint32(38, 0, true);       // external attrs
      cdv.setUint32(42, r.localOffset, true);
      cd.set(r.nameBytes, 46);
      await this.writable.write(cd);
      cdSize += cd.byteLength;
    }

    const eocd = new Uint8Array(22);
    const edv = new DataView(eocd.buffer);
    edv.setUint32(0, SIG_EOCD, true);
    edv.setUint16(4, 0, true);
    edv.setUint16(6, 0, true);
    edv.setUint16(8, this.records.length, true);
    edv.setUint16(10, this.records.length, true);
    edv.setUint32(12, cdSize, true);
    edv.setUint32(16, cdOffset, true);
    edv.setUint16(20, 0, true);
    await this.writable.write(eocd);
    await this.writable.close();
  }
}
