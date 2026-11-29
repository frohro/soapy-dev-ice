export interface TarFileEntry {
  path: string;
  content: string;
  mode?: number;
}

function encodeOctal(value: number, length: number): Uint8Array {
  const oct = value.toString(8).padStart(length - 1, '0');
  const bytes = new Uint8Array(length);
  for (let i = 0; i < length - 1; i++) {
    bytes[i] = oct.charCodeAt(i);
  }
  bytes[length - 1] = 0;
  return bytes;
}

function writeString(buf: Uint8Array, offset: number, str: string, maxLen: number): void {
  const encoder = new TextEncoder();
  const encoded = encoder.encode(str);
  const len = Math.min(encoded.length, maxLen);
  buf.set(encoded.subarray(0, len), offset);
}

export function buildTarBlob(entries: TarFileEntry[]): Blob {
  const encoder = new TextEncoder();
  const blocks: Uint8Array[] = [];

  for (const entry of entries) {
    const contentBytes = encoder.encode(entry.content);
    const header = new Uint8Array(512);

    writeString(header, 0, entry.path, 100);
    header.set(encodeOctal(entry.mode ?? 0o644, 8), 100);
    header.set(encodeOctal(0, 8), 108);
    header.set(encodeOctal(0, 8), 116);
    header.set(encodeOctal(contentBytes.length, 12), 124);
    header.set(encodeOctal(Math.floor(Date.now() / 1000), 12), 136);

    // Checksum field must be spaces during calculation
    for (let i = 148; i < 156; i++) {
      header[i] = 32;
    }

    header[156] = '0'.charCodeAt(0); // regular file
    writeString(header, 257, 'ustar', 6);
    header[263] = '0'.charCodeAt(0);
    header[264] = '0'.charCodeAt(0);

    let checksum = 0;
    for (let i = 0; i < 512; i++) {
      checksum += header[i];
    }
    const chkStr = checksum.toString(8).padStart(6, '0');
    writeString(header, 148, chkStr, 6);
    header[154] = 0;
    header[155] = 32;

    blocks.push(header);
    blocks.push(contentBytes);

    const rem = contentBytes.length % 512;
    if (rem !== 0) {
      blocks.push(new Uint8Array(512 - rem));
    }
  }

  // Two 512-byte zero blocks mark end of archive
  blocks.push(new Uint8Array(1024));

  const blobParts: BlobPart[] = blocks.map((b) => {
    const copy = new Uint8Array(b.byteLength);
    copy.set(b);
    return copy.buffer;
  });

  return new Blob(blobParts, { type: 'application/x-tar' });
}
