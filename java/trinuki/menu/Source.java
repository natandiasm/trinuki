package trinuki.menu;

import java.io.IOException;
import java.io.InterruptedIOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.channels.FileChannel;
import java.nio.charset.StandardCharsets;
import java.security.GeneralSecurityException;
import java.security.MessageDigest;
import java.util.zip.CRC32;
import java.util.zip.DataFormatException;
import java.util.zip.Inflater;

import javax.crypto.Cipher;
import javax.crypto.spec.IvParameterSpec;
import javax.crypto.spec.SecretKeySpec;

// Bytes that can be read at any place: a file, a part of it, or what is stored there compressed or encrypted. The import
// (Import) stacks them, so that a game is read once, in pieces, and never whole in memory. No Android in here.
abstract class Source {
  abstract long size();
  /** At least one byte into b, at most n, from that place; -1 at the end. */
  abstract int some(long at, byte[] b, int off, int n) throws IOException;

  /** Exactly n bytes, or the file is cut. */
  final void read(long at, byte[] b, int off, int n) throws IOException {
    if (at < 0 || at > size() - n) throw new Refused(Refused.CUT);
    while (n > 0) {
      int k = some(at, b, off, n);
      if (k <= 0) throw new Refused(Refused.CUT);
      at += k;
      off += k;
      n -= k;
    }
  }

  final ByteBuffer chunk(long at, int n) throws IOException {
    byte[] b = new byte[n];
    read(at, b, 0, n);
    return ByteBuffer.wrap(b).order(ByteOrder.LITTLE_ENDIAN);
  }

  final byte[] sha256(long at, long n) throws IOException {
    MessageDigest d = digest();
    byte[] b = new byte[(int) Math.min(1 << 18, n)];
    for (int k; n > 0; at += k, n -= k) {
      k = (int) Math.min(b.length, n);
      read(at, b, 0, k);
      d.update(b, 0, k);
    }
    return d.digest();
  }

  static MessageDigest digest() {
    try {
      return MessageDigest.getInstance("SHA-256");
    } catch (GeneralSecurityException e) {
      throw new IllegalStateException(e); // every Android has it
    }
  }

  static long u32(ByteBuffer b, int at) { return b.getInt(at) & 0xFFFFFFFFL; }

  static boolean magic(ByteBuffer b, int at, String text) {
    byte[] t = text.getBytes(StandardCharsets.ISO_8859_1);
    if (at + t.length > b.limit()) return false;
    for (int i = 0; i < t.length; ++i) if (b.get(at + i) != t[i]) return false;
    return true;
  }

  static long align(long x, long to) { return (x + to - 1) / to * to; }

  static final class OfFile extends Source {
    private final FileChannel f;
    private final long size;
    OfFile(FileChannel f) throws IOException {
      this.f = f;
      size = f.size();
    }
    @Override long size() { return size; }
    @Override int some(long at, byte[] b, int off, int n) throws IOException { return f.read(ByteBuffer.wrap(b, off, n), at); }
  }

  static final class Part extends Source {
    private final Source of;
    private final long start, size;
    Part(Source of, long start, long size) throws Refused {
      if (start < 0 || size < 0 || start > of.size() - size) throw new Refused(Refused.CUT);
      this.of = of;
      this.start = start;
      this.size = size;
    }
    @Override long size() { return size; }
    @Override int some(long at, byte[] b, int off, int n) throws IOException {
      return at >= size ? -1 : of.some(start + at, b, off, (int) Math.min(n, size - at));
    }
  }

  /** A deflated file of a zip: read forwards; a step back past its first bytes (kept) starts it over. */
  static final class Inflated extends Source {
    private final Source packed;
    private final long size, crc;
    private final byte[] head, in = new byte[65536], skipped = new byte[65536];
    private final CRC32 sum = new CRC32();
    private Inflater z = new Inflater(true);
    private long pos, fed;

    Inflated(Source packed, long size, long crc) {
      this.packed = packed;
      this.size = size;
      this.crc = crc;
      head = new byte[(int) Math.min(size, 1 << 20)];
    }

    @Override long size() { return size; }

    @Override int some(long at, byte[] b, int off, int n) throws IOException {
      if (at >= size) return -1;
      n = (int) Math.min(n, size - at);
      long kept = Math.min(pos, head.length);
      if (at < kept) {
        n = (int) Math.min(n, kept - at);
        System.arraycopy(head, (int) at, b, off, n);
        return n;
      }
      if (at < pos) {
        close();
        z = new Inflater(true);
        sum.reset();
        pos = fed = 0;
      }
      while (pos < at) {
        if (Thread.interrupted()) throw new InterruptedIOException();
        next(skipped, 0, (int) Math.min(skipped.length, at - pos));
      }
      return next(b, off, n);
    }

    private int next(byte[] b, int off, int n) throws IOException {
      try {
        for (int k; ; ) {
          k = z.inflate(b, off, n);
          if (k > 0) {
            if (pos < head.length) System.arraycopy(b, off, head, (int) pos, (int) Math.min(k, head.length - pos));
            pos += k;
            sum.update(b, off, k);
            if (pos == size && sum.getValue() != crc) throw new Refused("The zip is damaged. Copy it again and retry.");
            return k;
          }
          if (z.finished() || z.needsDictionary()) throw new Refused("The zip is damaged. Copy it again and retry.");
          if (z.needsInput()) {
            int m = packed.some(fed, in, 0, in.length);
            if (m <= 0) throw new Refused("The zip is damaged. Copy it again and retry.");
            fed += m;
            z.setInput(in, 0, m);
          }
        }
      } catch (DataFormatException e) {
        throw new Refused("The zip is damaged. Copy it again and retry.");
      }
    }

    void close() { z.end(); }
  }

  /** AES in counter mode: the part's first byte is at that counter. */
  static final class Ctr extends Source {
    private final Source of;
    private final SecretKeySpec key;
    private final byte[] counter;
    private Cipher c;
    private long next = -1;
    Ctr(Source of, byte[] key, byte[] counter) {
      this.of = of;
      this.key = new SecretKeySpec(key, "AES");
      this.counter = counter;
    }
    @Override long size() { return of.size(); }
    @Override int some(long at, byte[] b, int off, int n) throws IOException {
      n = of.some(at, b, off, n);
      if (n <= 0) return n;
      try {
        if (at != next) {
          byte[] iv = counter.clone();
          long carry = at >> 4;
          for (int i = 15; i >= 0 && carry != 0; --i) {
            carry += iv[i] & 0xFF;
            iv[i] = (byte) carry;
            carry >>= 8;
          }
          if (c == null) c = Cipher.getInstance("AES/CTR/NoPadding");
          c.init(Cipher.DECRYPT_MODE, key, new IvParameterSpec(iv));
          int into = (int) (at & 15);
          if (into > 0) c.update(new byte[into]);
        }
        apply(c, b, off, n);
        next = at + n;
      } catch (GeneralSecurityException e) {
        throw new IOException("This device could not decrypt the file: " + e.getMessage());
      }
      return n;
    }
  }

  /** AES in block chaining mode, over a whole number of blocks. */
  static final class Cbc extends Source {
    private final Source of;
    private final SecretKeySpec key;
    private final byte[] iv, block = new byte[1 << 16], last = new byte[16];
    private Cipher c;
    private long next = -1, blockAt = -1; // what the kept, decrypted piece holds
    private int blockSize;
    Cbc(Source of, byte[] key, byte[] iv) throws Refused {
      if (of.size() % 16 != 0) throw new Refused(Refused.DAMAGED);
      this.of = of;
      this.key = new SecretKeySpec(key, "AES");
      this.iv = iv;
    }
    @Override long size() { return of.size(); }
    @Override int some(long at, byte[] b, int off, int n) throws IOException {
      if (at >= size()) return -1;
      if (blockAt < 0 || at < blockAt || at >= blockAt + blockSize) fill(at & -16L);
      int from = (int) (at - blockAt);
      n = Math.min(n, blockSize - from);
      System.arraycopy(block, from, b, off, n);
      return n;
    }
    private void fill(long at) throws IOException {
      blockAt = -1;
      int n = (int) Math.min(block.length, size() - at);
      try {
        if (at != next) {
          if (at == 0) System.arraycopy(iv, 0, last, 0, 16);
          else of.read(at - 16, last, 0, 16);
          if (c == null) c = Cipher.getInstance("AES/CBC/NoPadding");
          c.init(Cipher.DECRYPT_MODE, key, new IvParameterSpec(last));
        }
        next = -1;
        of.read(at, block, 0, n);
        apply(c, block, 0, n);
      } catch (GeneralSecurityException e) {
        throw new IOException("This device could not decrypt the file: " + e.getMessage());
      }
      blockAt = at;
      blockSize = n;
      next = at + n;
    }
  }

  private static void apply(Cipher c, byte[] b, int off, int n) throws GeneralSecurityException {
    byte[] clear = c.update(b, off, n); // whole blocks, or a stream: all comes out at once
    if (clear == null || clear.length != n) throw new GeneralSecurityException("short output");
    System.arraycopy(clear, 0, b, off, n);
  }
}
