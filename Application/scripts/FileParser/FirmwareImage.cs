// Pure managed reader shared by Windows PowerShell 5.1 and PowerShell 7. No driver dependencies.
using System;
using System.Collections.Generic;
using System.IO;
using System.Text;

namespace LayeredUds
{
    public sealed class FirmwareSegment
    {
        public int Index;             // Zero-based position in the normalized image.
        public uint Address;          // First byte address.
        public byte[] Data;           // Exact file data, without padding across gaps.
        public int Length { get { return Data.Length; } }
    }

    public sealed class FirmwareImage
    {
        // Allows the PowerShell loader to detect a stale Add-Type assembly.
        public const string ParserRevision = "SREC-3";
        public bool UsesS9Compatibility;       // S3 data terminated by a 16-bit S9 marker.
        public string FileName, FileFormat, FilePath;
        public uint StartAddress, EndAddress; // Inclusive interval covering all segments.
        public long TotalSize;                // Number of data bytes, excluding address gaps.
        public FirmwareSegment[] Segments;
        public int SegmentCount { get { return Segments.Length; } }

        // Decode one hexadecimal character without allocating a substring for each byte.
        static int Digit(char c)
        {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            throw new FormatException("Invalid hexadecimal digit.");
        }

        // [I] start skips ':' or 'Sn'. Validate the complete record before using its address.
        static byte[] Decode(string line, int start)
        {
            int n = line.Length - start;
            int expected = start == 2 ? 255 : 0;
            if (n < 4 || n > 520 || (n & 1) != 0) throw new FormatException("Invalid record length.");
            byte[] bytes = new byte[n / 2];
            int sum = 0;
            for (int i = 0; i < bytes.Length; i++) {
                bytes[i] = (byte)((Digit(line[start++]) << 4) | Digit(line[start++]));
                sum += bytes[i];
            }
            if ((sum & 255) != expected) throw new FormatException("Checksum mismatch.");
            return bytes;
        }

        // [I] The caller has validated the record length. Addresses are big-endian.
        static uint Number(byte[] b, int offset, int width)
        {
            uint v = 0;
            for (int i = 0; i < width; i++) v = (v << 8) | b[offset + i];
            return v;
        }

        // [I] Record type digit. Keep the control and data address widths explicit.
        static int AddressWidth(int type)
        {
            switch (type) {
                case 0: case 1: case 5: case 9: return 2;
                case 2: case 6: case 8: return 3;
                case 3: case 7: return 4;
                default: throw new FormatException("Unsupported S-Record type.");
            }
        }

        // [I] Read a single file. Reject truncation, wrapping, overlapping data and trailing records.
        public static FirmwareImage Read(string path, bool intel)
        {
            var rows = new SortedDictionary<uint, byte[]>();
            int lineNo = 0, dataType = 0;
            bool legacyS9 = false;
            bool end = false, counted = false, entry = false, header = false;
            long page = 0;
            try {
                foreach (string raw in File.ReadLines(path, Encoding.ASCII)) {
                    lineNo++;
                    string s = raw.Trim();
                    if (s.Length == 0) continue;
                    if (end) throw new FormatException("Record after termination.");
                    byte[] b;
                    long address;
                    int offset, size;
                    if (intel) {
                        if (s[0] != ':') throw new FormatException("Expected Intel HEX.");
                        b = Decode(s, 1);
                        size = b[0]; offset = 4;
                        if (b.Length != size + 5) throw new FormatException("HEX byte count mismatch.");
                        uint low = Number(b, 1, 2);
                        if (b[3] != 0 && low != 0) throw new FormatException("Unexpected control address.");
                        switch (b[3]) {
                            case 0:
                                if (low + size > 65536) throw new FormatException("Data crosses a 64 KiB page.");
                                address = page + low;
                                break;
                            case 1:
                                if (size != 0) throw new FormatException("Malformed EOF.");
                                end = true; continue;
                            case 2: case 4:
                                if (size != 2) throw new FormatException("Malformed base address.");
                                page = (long)Number(b, 4, 2) << (b[3] == 2 ? 4 : 16);
                                continue;
                            case 3: case 5:
                                if (size != 4 || entry) throw new FormatException("Invalid start address record.");
                                entry = true; continue;
                            default: throw new FormatException("Unsupported HEX record.");
                        }
                    } else {
                        if (s.Length < 4 || (s[0] != 'S' && s[0] != 's')) throw new FormatException("Expected S-Record.");
                        int type = Digit(s[1]);
                        int w = AddressWidth(type);
                        b = Decode(s, 2); offset = 1 + w;
                        size = b.Length - offset - 1;
                        if (b.Length != b[0] + 1 || size < 0) throw new FormatException("S-Record count mismatch.");
                        address = Number(b, 1, w);
                        if (type == 0) {
                            if (header || rows.Count != 0 || address != 0) throw new FormatException("Invalid S0 header.");
                            header = true; continue;
                        }
                        if (type == 5 || type == 6) {
                            if (counted || size != 0 || address != rows.Count) throw new FormatException("Data record count mismatch.");
                            counted = true; continue;
                        }
                        if (type >= 7) {
                            // S7/S8/S9 contain an execution start address and no download data.
                            // Values such as FFFFFFFF never change the image range or payload.
                            if (dataType == 0)
                                throw new FormatException(String.Format("S{0} termination before any data record.", type));
                            int expectedType = 10 - dataType;
                            // Some exporters close S3 data with an S9 marker. Decode has already
                            // verified the checksum and the byte count matches the actual line.
                            legacyS9 = dataType == 3 && type == 9 && b[0] == 3;
                            if (size != 0 || (type != expectedType && !legacyS9))
                                throw new FormatException(String.Format(
                                    "Invalid termination record. Data=S{0}, expected=S{1}, actual=S{2}, count=0x{3:X2}, extra bytes={4}.",
                                    dataType, expectedType, type, b[0], size));
                            end = true; continue;
                        }
                        if (counted) throw new FormatException("Data follows S5/S6 record count.");
                        if (dataType != 0 && dataType != type)
                            throw new FormatException(String.Format("Mixed S{0} and S{1} data records.", dataType, type));
                        if (address + size > (1L << (8 * w))) throw new FormatException("Address exceeds record width.");
                        dataType = type;
                    }
                    if (size == 0 || address + size > 0x100000000L || rows.ContainsKey((uint)address))
                        throw new FormatException("Empty, duplicate or overflowing data record.");
                    byte[] data = new byte[size];
                    Buffer.BlockCopy(b, offset, data, 0, size);
                    rows.Add((uint)address, data);
                }
                if (rows.Count == 0) throw new FormatException("No data records.");
                if (!end) throw new FormatException(intel ? "Missing Intel HEX EOF." :
                    String.Format("Missing S{0} termination after S{1} data.", 10 - dataType, dataType));
            } catch (FormatException e) {
                // PowerShell package preflight reports GetBaseException(). Keep context on that exception.
                throw new InvalidDataException(String.Format("{0}, line {1}: {2}", path, lineNo, e.Message));
            }
            var image = new FirmwareImage { FileName = Path.GetFileName(path), FilePath = path,
                                             FileFormat = intel ? "IntelHex" : "SRecord" };
            image.UsesS9Compatibility = legacyS9;
            var segments = new List<FirmwareSegment>();
            long next = -1;
            uint first = 0;
            using (var stream = new MemoryStream()) {
                foreach (var row in rows) {
                    if (row.Key < next) throw new InvalidDataException(String.Format("{0}: overlap at 0x{1:X8}.", path, row.Key));
                    if (row.Key != next) {
                        if (next >= 0) segments.Add(new FirmwareSegment {Index=segments.Count, Address=first, Data=stream.ToArray()});
                        stream.SetLength(0);
                        first = row.Key;
                    }
                    stream.Write(row.Value, 0, row.Value.Length);
                    next = (long)row.Key + row.Value.Length;
                    image.TotalSize += row.Value.Length;
                }
                segments.Add(new FirmwareSegment {Index=segments.Count, Address=first, Data=stream.ToArray()});
            }
            image.StartAddress = segments[0].Address;
            image.EndAddress = (uint)(next - 1);
            image.Segments = segments.ToArray();
            return image;
        }
    }
}
