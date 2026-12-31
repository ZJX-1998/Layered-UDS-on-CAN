// C# 5 compatible x86 binding. The vehicle supplier provides the implementation.
using System;
using System.IO;
using System.Runtime.InteropServices;
using System.ComponentModel;

namespace LayeredUds
{
    public sealed class SecurityAlgorithm : IDisposable
    {
        public enum VKeyGenResultEx : int
        {
            KGRE_Ok = 0, KGRE_BufferToSmall = 1, KGRE_SecurityLevelInvalid = 2,
            KGRE_VariantInvalid = 3, KGRE_UnspecifiedError = 4
        }

        // All array sizes count bytes. The final C++ reference refers to a 32-bit output length.
        [UnmanagedFunctionPointer(CallingConvention.Cdecl, CharSet = CharSet.Ansi)]
        delegate VKeyGenResultEx KeyFunction([In] byte[] seed, ushort seedSize, uint level,
            [MarshalAs(UnmanagedType.LPStr)] string variant, [In, Out] byte[] key, uint capacity, out uint size);

        [DllImport("kernel32.dll", CharSet=CharSet.Unicode, SetLastError=true, ExactSpelling=true)]
        static extern IntPtr LoadLibraryExW(string path, IntPtr file, uint flags);
        [DllImport("kernel32.dll", CharSet=CharSet.Ansi, SetLastError=true, ExactSpelling=true)]
        static extern IntPtr GetProcAddress(IntPtr module, string name);
        [DllImport("kernel32.dll", SetLastError=true)]
        static extern bool FreeLibrary(IntPtr module);

        IntPtr module;               // Owned until Dispose, including all delegate invocations.
        KeyFunction generate;
        const int Capacity = 32;      // Vendor output buffer limit in bytes.
        static readonly string[] Exports = { "GenerateKeyEx", "_GenerateKeyEx" };

        // [I] Convert an export RVA to a bounded on-disk section offset, without executing the DLL.
        static int Offset(byte[] data, int sections, int count, uint rva, int bytes)
        {
            for (int i = 0; i < count; i++) {
                int pos = sections + 40 * i;
                long delta = (long)rva - BitConverter.ToUInt32(data, pos + 12);
                long off = BitConverter.ToUInt32(data, pos + 20) + delta;
                if (delta >= 0 && delta + bytes <= BitConverter.ToUInt32(data, pos + 16) &&
                    off + bytes <= data.Length) return (int)off;
            }
            throw new InvalidDataException("Invalid PE section or export RVA.");
        }

        // [I] Offline PE32, x86, DLL and named-export preflight. Does not load dependencies.
        public static void Validate(string path)
        {
            byte[] b = File.ReadAllBytes(path);
            if (b.Length < 64 || BitConverter.ToUInt16(b, 0) != 0x5a4d) throw new InvalidDataException("Missing MZ header.");
            int p = BitConverter.ToInt32(b, 60);
            if (p < 64 || p > b.Length - 128 || BitConverter.ToUInt32(b,p) != 0x4550 ||
                BitConverter.ToUInt16(b,p+4) != 0x14c || (BitConverter.ToUInt16(b,p+22) & 0x2000)==0 ||
                BitConverter.ToUInt16(b,p+24) != 0x10b) throw new InvalidDataException("Expected a Windows x86 PE32 DLL.");
            int count = BitConverter.ToUInt16(b,p+6);
            int header = BitConverter.ToUInt16(b,p+20);
            if (header < 104 || p + 24L + header + count * 40L > b.Length ||
                BitConverter.ToUInt32(b,p+116) == 0) throw new InvalidDataException("Invalid PE headers.");
            int table = p + 24 + header;
            int dir = Offset(b,table,count,BitConverter.ToUInt32(b,p+120),40);
            int names = BitConverter.ToInt32(b,dir+24);
            if (names <= 0 || names > 65536) throw new InvalidDataException("Invalid export count.");
            int list = Offset(b,table,count,BitConverter.ToUInt32(b,dir+32),4*names);
            for (int i=0; i<names; i++) {
                int j = Offset(b,table,count,BitConverter.ToUInt32(b,list+4*i),1);
                foreach (string name in Exports)
                    if (j <= b.Length-name.Length-1 && b[j+name.Length]==0 &&
                        System.Text.Encoding.ASCII.GetString(b,j,name.Length)==name) return;
            }
            throw new EntryPointNotFoundException("Missing x86 cdecl GenerateKeyEx export.");
        }

        // Resolve only from the requested directory and Windows System32. Never change the process CWD.
        public SecurityAlgorithm(string path)
        {
            if (IntPtr.Size != 4 || Environment.OSVersion.Platform != PlatformID.Win32NT)
                throw new PlatformNotSupportedException("Use x86 Windows PowerShell.");
            path = Path.GetFullPath(path);
            Validate(path);
            module = LoadLibraryExW(path, IntPtr.Zero, 0x100 | 0x800);
            if (module == IntPtr.Zero) throw new Win32Exception(Marshal.GetLastWin32Error());
            try {
                foreach (string name in Exports) {
                    IntPtr entry = GetProcAddress(module, name);
                    if (entry == IntPtr.Zero) continue;
                    generate = (KeyFunction)Marshal.GetDelegateForFunctionPointer(entry, typeof(KeyFunction));
                    return;
                }
                throw new EntryPointNotFoundException("GenerateKeyEx");
            } catch { Dispose(); throw; }
        }

        // [I] Seed from the ECU, odd access level and configured ECU name. [O] Exact output bytes.
        public byte[] Generate(byte[] seed, uint level, string variant)
        {
            if (generate == null) throw new ObjectDisposedException("SecurityAlgorithm");
            if (seed == null || seed.Length < 1 || seed.Length > ushort.MaxValue ||
                String.IsNullOrEmpty(variant) || variant.IndexOf('\0') >= 0) throw new ArgumentException("Invalid seed or ECU name.");
            byte[] buffer = new byte[Capacity];
            try {
                uint size;
                VKeyGenResultEx rc = generate(seed, (ushort)seed.Length, level, variant, buffer, Capacity, out size);
                if (rc != VKeyGenResultEx.KGRE_Ok) throw new InvalidOperationException("GenerateKeyEx: " + rc);
                if (size == 0 || size > Capacity) throw new InvalidDataException("Invalid GenerateKeyEx output length.");
                byte[] key = new byte[size];
                Buffer.BlockCopy(buffer, 0, key, 0, (int)size);
                return key;
            } finally { Array.Clear(buffer, 0, buffer.Length); }
        }

        public void Dispose()
        {
            generate = null;
            if (module != IntPtr.Zero) { FreeLibrary(module); module = IntPtr.Zero; }
        }
    }
}
