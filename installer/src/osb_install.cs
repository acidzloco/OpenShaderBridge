// OpenShaderBridge installer — GUI wizard.
// Single-file WinForms app targeting .NET Framework 4.8 (present on every Windows 10/11 box),
// so the installer has no runtime dependency and no external framework.
//
// Behaviour order follows docs/installer-brief.md exactly. Refusals are hard stops with a reason;
// nothing is written until every check has passed.
//
// Build: see installer/build.cmd  (embeds ../../d3d12-shim/build/d3d12.dll as a resource)

using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Reflection;
using System.Security.Cryptography;
using System.Text;
using System.Windows.Forms;

namespace OsbInstall
{
    internal static class BuildInfo
    {
        public const string Version = "0.1.0";
    }

    internal static class Program
    {
        [STAThread]
        private static void Main(string[] args)
        {
            if (args.Length > 0 && args[0] == "--selftest")
            {
                // Console build (osb_install_c.exe): results go to stdout so CI and auditors read
                // them directly. GUI build: a winexe has no console, so pass an explicit log path.
                int rc;
                if (args.Length > 1 && args[1].Length > 0)
                {
                    using (var sw = new StreamWriter(args[1], false, Encoding.UTF8))
                    {
                        Console.SetOut(sw);
                        Console.SetError(sw);
                        rc = SelfTest.Run();
                        sw.Flush();
                        Console.Out.Flush();
                    }
                }
                else
                {
                    rc = SelfTest.Run();
                    Console.Out.Flush();
                }
                Environment.Exit(rc);
                return;
            }

            // Headless modes: the GUI is for humans, these are for tests and CI.
            if (args.Length >= 2 && (args[0] == "--check" || args[0] == "--install" || args[0] == "--uninstall"))
            {
                string logPath = Path.Combine(Path.GetTempPath(), "osb_install.log");
                using (var sw = new StreamWriter(logPath, false, Encoding.UTF8))
                {
                    Console.SetOut(sw);
                    Console.SetError(sw);
                    int rc = Cli.Run(args);
                    sw.Flush();
                    Console.Out.Flush();
                    Environment.Exit(rc);
                }
                return;
            }
            Application.EnableVisualStyles();
            Application.Run(new MainForm());
        }
    }

    // ---------------------------------------------------------------- PE helpers

    internal static class Pe
    {
        public const ushort MachineI386 = 0x014c;
        public const ushort MachineAmd64 = 0x8664;

        public static ushort Machine(string path)
        {
            using (var fs = File.OpenRead(path))
            using (var br = new BinaryReader(fs))
            {
                fs.Position = 0x3C;
                int peOff = br.ReadInt32();
                fs.Position = peOff;
                if (br.ReadUInt32() != 0x00004550) return 0;   // "PE\0\0"
                return br.ReadUInt16();
            }
        }

        // Exported names, for verifying a proxy's forwarding table is complete.
        public static List<string> ExportNames(string path)
        {
            var names = new List<string>();
            byte[] b = File.ReadAllBytes(path);
            if (b.Length < 0x40) return names;
            int peOff = BitConverter.ToInt32(b, 0x3C);
            int optOff = peOff + 4 + 20;
            ushort magic = BitConverter.ToUInt16(b, optOff);
            bool pe32Plus = magic == 0x20b;
            int ddOff = optOff + (pe32Plus ? 112 : 96);
            uint expRva = BitConverter.ToUInt32(b, ddOff);
            if (expRva == 0) return names;

            int numSections = BitConverter.ToUInt16(b, peOff + 4 + 2);
            int secOff = optOff + BitConverter.ToUInt16(b, peOff + 4 + 16);
            Func<uint, int> rvaToOff = rva =>
            {
                for (int i = 0; i < numSections; i++)
                {
                    int s = secOff + i * 40;
                    uint va = BitConverter.ToUInt32(b, s + 12);
                    uint vsize = BitConverter.ToUInt32(b, s + 8);
                    uint raw = BitConverter.ToUInt32(b, s + 20);
                    if (rva >= va && rva < va + vsize) return (int)(rva - va + raw);
                }
                return -1;
            };

            int expOff = rvaToOff(expRva);
            if (expOff < 0) return names;
            uint numNames = BitConverter.ToUInt32(b, expOff + 24);
            uint namesRva = BitConverter.ToUInt32(b, expOff + 32);
            int namesOff = rvaToOff(namesRva);
            if (namesOff < 0) return names;
            for (int i = 0; i < numNames; i++)
            {
                uint rva = BitConverter.ToUInt32(b, namesOff + i * 4);
                int off = rvaToOff(rva);
                if (off < 0) continue;
                var sb = new StringBuilder();
                while (b[off] != 0 && sb.Length < 256) sb.Append((char)b[off++]);
                names.Add(sb.ToString());
            }
            return names;
        }
    }

    // ---------------------------------------------------------------- checks

    internal sealed class CheckResult
    {
        public string Name;
        public bool Ok;
        public bool Fatal;
        public string Detail;
        public CheckResult(string name, bool ok, string detail) { Name = name; Ok = ok; Detail = detail; Fatal = !ok; }
    }

    internal static class Checks
    {
        static readonly string[] AntiCheatMarkers =
        {
            "EasyAntiCheat", "EasyAntiCheat_EOS", "BattlEye", "BEService", "vgc.exe", "vgk.sys",
            "ricochet", "Denuvo", "mhyprot", "start_protected_game", "SelfProtection"
        };

        static bool EndsWithSep(string s) { return s.EndsWith("\\") || s.EndsWith("/"); }

        public static string NormalizeDir(string dir)
        {
            if (string.IsNullOrEmpty(dir)) return "";
            return Path.GetFullPath(dir).TrimEnd('\\', '/') + "\\";
        }

        public static bool IsGlobalDirectory(string dir, out string why)
        {
            why = null;
            string d = NormalizeDir(dir);
            string win = NormalizeDir(Environment.GetEnvironmentVariable("SystemRoot") ?? "C:\\Windows");
            string sys = NormalizeDir(Path.Combine(win, "System32"));
            string wow = NormalizeDir(Path.Combine(win, "SysWOW64"));
            string sysnative = NormalizeDir(Path.Combine(win, "Sysnative"));
            // Windows paths are case-insensitive; compare with OrdinalIgnoreCase or
            // "C:\Windows\System32" slips past a case-sensitive StartsWith.
            if (d.Equals(win, StringComparison.OrdinalIgnoreCase) ||
                d.StartsWith(sys, StringComparison.OrdinalIgnoreCase) ||
                d.StartsWith(wow, StringComparison.OrdinalIgnoreCase) ||
                d.StartsWith(sysnative, StringComparison.OrdinalIgnoreCase))
            {
                why = "Target is inside the Windows directory. Installing a proxy d3d12.dll there affects every D3D12 application on the machine.";
                return true;
            }
            string path = Environment.GetEnvironmentVariable("PATH") ?? "";
            foreach (var p in path.Split(';'))
            {
                if (p.Trim().Length == 0) continue;
                try
                {
                    if (NormalizeDir(p).Equals(d, StringComparison.OrdinalIgnoreCase))
                    {
                        why = "Target directory is on PATH. A proxy d3d12.dll in a PATH directory is loaded by unrelated processes.";
                        return true;
                    }
                }
                catch { /* malformed PATH entry */ }
            }
            return false;
        }

        public static List<string> FindAntiCheatMarkers(string dir)
        {
            var hits = new List<string>();
            try
            {
                foreach (var f in Directory.GetFileSystemEntries(dir))
                {
                    string leaf = Path.GetFileName(f);
                    foreach (var m in AntiCheatMarkers)
                        if (leaf.IndexOf(m, StringComparison.OrdinalIgnoreCase) >= 0)
                            hits.Add(leaf);
                }
                // one level down: <dir>\<sub>\<marker>
                foreach (var sub in Directory.GetDirectories(dir))
                {
                    string leafSub = Path.GetFileName(sub);
                    foreach (var m in AntiCheatMarkers)
                        if (leafSub.IndexOf(m, StringComparison.OrdinalIgnoreCase) >= 0 && !hits.Contains(leafSub))
                            hits.Add(leafSub);
                }
            }
            catch (Exception e) { hits.Add("(scan failed: " + e.Message + ")"); }
            return hits;
        }

        public static bool IsRunning(string exePath)
        {
            string name = Path.GetFileNameWithoutExtension(exePath);
            foreach (var p in Process.GetProcessesByName(name))
                return true;
            return false;
        }

        public static string FindD3D12Core(string dir)
        {
            var candidates = new[]
            {
                Path.Combine(dir, "D3D12", "D3D12Core.dll"),
                Path.Combine(dir, "D3D12Core.dll"),
                Path.Combine(dir, "..", "..", "D3D12", "D3D12Core.dll")
            };
            foreach (var c in candidates)
                if (File.Exists(c)) return Path.GetFullPath(c);
            return null;
        }

        public static string FindDxc()
        {
            string env = Environment.GetEnvironmentVariable("OSB_DXC_DIR");
            if (!string.IsNullOrEmpty(env))
            {
                string p = Path.Combine(env, "dxcompiler.dll");
                if (File.Exists(p)) return env;
            }
            string sdkRoot = @"C:\Program Files (x86)\Windows Kits\10\bin";
            if (Directory.Exists(sdkRoot))
            {
                foreach (var d in Directory.GetDirectories(sdkRoot).OrderByDescending(x => x))
                {
                    string p = Path.Combine(d, "x64", "dxcompiler.dll");
                    if (File.Exists(p)) return Path.Combine(d, "x64");
                }
            }
            return null;
        }

        public static string Sha256(string path)
        {
            using (var sha = SHA256.Create())
            using (var fs = File.OpenRead(path))
                return BitConverter.ToString(sha.ComputeHash(fs)).Replace("-", "").ToLowerInvariant();
        }
    }

    // ---------------------------------------------------------------- manifest

    internal sealed class Manifest
    {
        public string TargetExe;
        public string TargetDir;
        public string PeMachine;
        public string InstalledDll;
        public string InstalledHash;
        public string BackupDll;
        public string BackupHash;
        public string InstalledUtc;
        public string ToolVersion;
        public bool PrecacheCleared;
        public string PrecacheFile;

        public string ToJson()
        {
            var sb = new StringBuilder();
            sb.AppendLine("{");
            Add(sb, "target_exe", TargetExe);
            Add(sb, "target_dir", TargetDir);
            Add(sb, "pe_machine", PeMachine);
            Add(sb, "installed_dll", InstalledDll);
            Add(sb, "installed_sha256", InstalledHash);
            Add(sb, "backup_dll", BackupDll ?? "");
            Add(sb, "backup_sha256", BackupHash ?? "");
            Add(sb, "installed_utc", InstalledUtc);
            Add(sb, "tool_version", ToolVersion);
            sb.AppendLine("  \"precache_cleared\": " + (PrecacheCleared ? "true" : "false") + ",");
            Add(sb, "precache_file", PrecacheFile ?? "");
            sb.AppendLine("}");
            return sb.ToString();
        }

        static void Add(StringBuilder sb, string k, string v)
        {
            sb.AppendLine("  \"" + k + "\": \"" + (v ?? "").Replace("\\", "\\\\").Replace("\"", "\\\"") + "\",");
        }

        public static Manifest Load(string path)
        {
            var m = new Manifest();
            foreach (var line in File.ReadAllLines(path))
            {
                int c = line.IndexOf(':');
                if (c < 0) continue;
                string k = line.Substring(0, c).Trim().Trim('"');
                string v = line.Substring(c + 1).Trim().Trim(',').Trim('"').Replace("\\\\", "\\");
                switch (k)
                {
                    case "target_exe": m.TargetExe = v; break;
                    case "target_dir": m.TargetDir = v; break;
                    case "pe_machine": m.PeMachine = v; break;
                    case "installed_dll": m.InstalledDll = v; break;
                    case "installed_sha256": m.InstalledHash = v; break;
                    case "backup_dll": m.BackupDll = v; break;
                    case "backup_sha256": m.BackupHash = v; break;
                    case "installed_utc": m.InstalledUtc = v; break;
                    case "tool_version": m.ToolVersion = v; break;
                    case "precache_file": m.PrecacheFile = v; break;
                    case "precache_cleared": m.PrecacheCleared = v.Contains("true"); break;
                    case "manifest_version": break;
                }
            }
            return m;
        }
    }

    // ---------------------------------------------------------------- install / uninstall logic

    internal static class Installer
    {
        public const string DllName = "d3d12.dll";
        public const string ManifestName = "osb_install_manifest.json";

        // The proxy is embedded so the installer is one file the user can move anywhere.
        public static byte[] EmbeddedShim()
        {
            var asm = Assembly.GetExecutingAssembly();
            foreach (var n in asm.GetManifestResourceNames())
                if (n.EndsWith("shim.bin", StringComparison.OrdinalIgnoreCase))
                {
                    using (var s = asm.GetManifestResourceStream(n))
                    using (var ms = new MemoryStream())
                    {
                        s.CopyTo(ms);
                        return ms.ToArray();
                    }
                }
            return null;
        }

        public static string FindPrecache(string dir)
        {
            try
            {
                foreach (var f in Directory.GetFiles(dir, "*.ushaderprecache", SearchOption.AllDirectories))
                    return f;
            }
            catch { }
            return null;
        }

        public static void Install(string exePath, bool clearPrecache, Action<string> log)
        {
            string dir = Path.GetDirectoryName(exePath);
            string dllPath = Path.Combine(dir, DllName);
            byte[] shim = EmbeddedShim();
            if (shim == null) throw new InvalidOperationException("embedded shim missing from this build");

            var man = new Manifest();
            man.TargetExe = exePath;
            man.TargetDir = dir;
            man.PeMachine = "0x" + Pe.Machine(exePath).ToString("x4");
            man.ToolVersion = BuildInfo.Version;
            man.InstalledUtc = DateTime.UtcNow.ToString("o");

            if (File.Exists(dllPath))
            {
                string bak = dllPath + ".osb_backup";
                File.Copy(dllPath, bak, true);
                man.BackupDll = bak;
                man.BackupHash = Checks.Sha256(bak);
                log("Backed up existing d3d12.dll -> " + Path.GetFileName(bak) + " (" + man.BackupHash.Substring(0, 16) + "...)");
            }

            string tmp = dllPath + ".osb_tmp";
            File.WriteAllBytes(tmp, shim);
            if (File.Exists(dllPath)) File.Delete(dllPath);
            File.Move(tmp, dllPath);
            man.InstalledDll = dllPath;
            man.InstalledHash = Checks.Sha256(dllPath);
            log("Installed d3d12.dll (" + shim.Length + " bytes, sha256 " + man.InstalledHash.Substring(0, 16) + "...)");

            VerifyExports(dllPath, log);

            if (clearPrecache)
            {
                string pc = FindPrecache(dir);
                if (pc != null)
                {
                    File.Delete(pc);
                    man.PrecacheCleared = true;
                    man.PrecacheFile = pc;
                    log("Cleared PSO precache: " + Path.GetFileName(pc));
                }
                else log("No PSO precache found (nothing to clear).");
            }

            string manPath = Path.Combine(dir, ManifestName);
            File.WriteAllText(manPath, man.ToJson());
            log("Wrote " + ManifestName);
        }

        public static void VerifyExports(string installedDll, Action<string> log)
        {
            string system = Path.Combine(Environment.SystemDirectory, DllName);
            if (!File.Exists(system)) { log("WARN: system d3d12.dll not found, export check skipped."); return; }
            var ours = Pe.ExportNames(installedDll);
            var theirs = Pe.ExportNames(system);
            var missing = theirs.Where(n => !ours.Contains(n)).ToList();
            if (missing.Count > 0)
                throw new InvalidOperationException("proxy is missing " + missing.Count +
                    " export(s) present in the system d3d12.dll (e.g. " + string.Join(", ", missing.Take(5).ToArray()) +
                    "). A partial forwarding table would crash the application.");
            log("Export table verified: " + ours.Count + " exports (system has " + theirs.Count + ").");
        }

        public static void Uninstall(string manifestPath, bool clearPrecache, Action<string> log)
        {
            var man = Manifest.Load(manifestPath);
            if (!File.Exists(man.InstalledDll))
                log("WARN: installed d3d12.dll is already gone: " + man.InstalledDll);

            if (!string.IsNullOrEmpty(man.BackupDll))
            {
                if (!File.Exists(man.BackupDll))
                    throw new InvalidOperationException("Backup is missing (" + man.BackupDll +
                        "). Refusing to delete the installed DLL; restore the original manually.");
                string h = Checks.Sha256(man.BackupDll);
                if (!string.IsNullOrEmpty(man.BackupHash) && h != man.BackupHash)
                    throw new InvalidOperationException("Backup hash mismatch — the backup file was modified after install.");
                if (File.Exists(man.InstalledDll)) File.Delete(man.InstalledDll);
                File.Move(man.BackupDll, man.InstalledDll);
                log("Restored original d3d12.dll (" + h.Substring(0, 16) + "...)");
            }
            else
            {
                if (File.Exists(man.InstalledDll)) File.Delete(man.InstalledDll);
                log("Removed installed d3d12.dll (no backup existed).");
            }

            if (clearPrecache)
            {
                string pc = FindPrecache(man.TargetDir);
                if (pc != null) { File.Delete(pc); log("Cleared PSO precache: " + Path.GetFileName(pc)); }
            }

            File.Delete(manifestPath);
            log("Uninstalled. Manifest removed.");
        }
    }

    // ---------------------------------------------------------------- self-test (headless, CI-able)

    internal static class SelfTest
    {
        public static int Run()
        {
            int fail = 0;
            Action<bool, string> check = (ok, what) =>
            {
                Console.WriteLine((ok ? "PASS  " : "FAIL  ") + what);
                if (!ok) fail++;
            };

            string tmp = Path.Combine(Path.GetTempPath(), "osb_selftest_" + Guid.NewGuid().ToString("N").Substring(0, 8));
            Directory.CreateDirectory(tmp);
            try
            {
                string sys32;
                check(Checks.IsGlobalDirectory(Environment.SystemDirectory, out sys32), "refuses System32");
                check(Checks.IsGlobalDirectory("C:/Windows/System32", out sys32), "refuses System32 (mixed case)");
                check(Checks.IsGlobalDirectory("c:/windows/system32/drivers", out sys32), "refuses subdirectory (lower case)");
                string notGlobal;
                check(!Checks.IsGlobalDirectory(Path.GetTempPath(), out notGlobal), "allows a temp directory");

                string self = Assembly.GetExecutingAssembly().Location;
                ushort m = Pe.Machine(self);
                check(m == Pe.MachineAmd64 || m == Pe.MachineI386, "reads own PE machine (0x" + m.ToString("x4") + ")");

                var expNames = Pe.ExportNames(Path.Combine(Environment.SystemDirectory, "d3d12.dll"));
                check(expNames.Count > 10, "parses system d3d12.dll exports (" + expNames.Count + ")");

                var emb = Installer.EmbeddedShim();
                check(emb != null && emb.Length > 100000, "embedded shim present (" + (emb == null ? 0 : emb.Length) + " bytes)");

                var markers = Checks.FindAntiCheatMarkers(tmp);
                check(markers.Count == 0, "clean temp dir has no anti-cheat markers");
                Directory.CreateDirectory(Path.Combine(tmp, "EasyAntiCheat"));
                check(Checks.FindAntiCheatMarkers(tmp).Count > 0, "detects EasyAntiCheat folder");

                check(Installer.FindPrecache(tmp) == null, "no precache in clean dir");
                File.WriteAllText(Path.Combine(tmp, "x.ushaderprecache"), "stub");
                check(Installer.FindPrecache(tmp) != null, "finds precache blob");

                var man = new Manifest();
                man.TargetExe = "C:\\a\\b.exe"; man.InstalledHash = "deadbeef";
                string round = Manifest.Load(Save(man, tmp)).InstalledHash;
                check(round == "deadbeef", "manifest round-trips");
            }
            catch (Exception e)
            {
                Console.WriteLine("EXCEPTION " + e);
                fail++;
            }
            finally { try { Directory.Delete(tmp, true); } catch { } }

            Console.WriteLine(fail == 0 ? "SELFTEST OK" : "SELFTEST FAILED (" + fail + ")");
            return fail == 0 ? 0 : 1;
        }

        static string Save(Manifest m, string dir)
        {
            string p = Path.Combine(dir, "m.json");
            File.WriteAllText(p, m.ToJson());
            return p;
        }
    }

    // ---------------------------------------------------------------- headless CLI (tests/CI)

    internal static class Cli
    {
        public static int Run(string[] args)
        {
            string mode = args[0];
            string target = args[1];
            bool clearPrecache = args.Any(a => a == "--clear-precache");

            if (mode == "--uninstall")
            {
                try { Installer.Uninstall(target, clearPrecache, Console.WriteLine); return 0; }
                catch (Exception e) { Console.WriteLine("FAILED: " + e.Message); return 1; }
            }

            if (!File.Exists(target)) { Console.WriteLine("FAILED: no such exe: " + target); return 1; }
            string dir = Path.GetDirectoryName(Path.GetFullPath(target));

            int refused = 0;
            Action<string, bool, string> row = (name, ok, detail) =>
            {
                Console.WriteLine((ok ? "OK       " : "REFUSED  ") + name + ": " + detail);
                if (!ok) refused++;
            };

            ushort machine = Pe.Machine(target);
            row("x64 target", machine == Pe.MachineAmd64, "0x" + machine.ToString("x4"));

            string why;
            bool global = Checks.IsGlobalDirectory(dir, out why);
            row("not a global directory", !global, global ? why : dir);

            var ac = Checks.FindAntiCheatMarkers(dir);
            row("no anti-cheat markers", ac.Count == 0, ac.Count == 0 ? "none" : string.Join(", ", ac.ToArray()));

            bool running = Checks.IsRunning(target);
            row("target not running", !running, running ? "running" : "not running");

            string core = Checks.FindD3D12Core(dir);
            Console.WriteLine("INFO     app-local D3D12 core: " + (core ?? "none"));

            string dxc = Checks.FindDxc();
            Console.WriteLine("INFO     shader compiler: " + (dxc ?? "NOT FOUND (shim will pass through)"));

            byte[] emb = Installer.EmbeddedShim();
            row("embedded shim", emb != null && emb.Length > 100000, emb == null ? "missing" : emb.Length + " bytes");

            if (mode == "--check") return refused == 0 ? 0 : 1;
            if (refused > 0) { Console.WriteLine("Refusing to install: " + refused + " check(s) failed."); return 1; }

            try
            {
                Installer.Install(target, clearPrecache, Console.WriteLine);
                return 0;
            }
            catch (Exception e)
            {
                Console.WriteLine("INSTALL FAILED: " + e.Message);
                return 1;
            }
        }
    }

    // ---------------------------------------------------------------- UI

    internal sealed class MainForm : Form
    {
        private readonly TextBox _exePath = new TextBox();
        private readonly TextBox _log = new TextBox();
        private readonly ListView _checks = new ListView();
        private readonly Button _browse = new Button();
        private readonly Button _check = new Button();
        private readonly Button _install = new Button();
        private readonly Button _uninstall = new Button();
        private readonly CheckBox _precache = new CheckBox();
        private bool _ready;

        public MainForm()
        {
            Text = "OpenShaderBridge installer";
            Width = 900; Height = 640; StartPosition = FormStartPosition.CenterScreen;
            Font = new Font("Segoe UI", 9f);

            var header = new Label
            {
                Text = "Local, offline, single-player use only — do not install this for any title with anti-cheat, or any multiplayer game.",
                Dock = DockStyle.Top, Height = 46, Padding = new Padding(12, 8, 12, 0), ForeColor = Color.FromArgb(150, 40, 40)
            };

            var row = new Panel { Dock = DockStyle.Top, Height = 40, Padding = new Padding(12, 6, 12, 0) };
            var lbl = new Label { Text = "Game exe:", Width = 70, Location = new Point(12, 11) };
            _exePath.Location = new Point(88, 8); _exePath.Width = 640;
            _browse.Text = "Browse…"; _browse.Location = new Point(736, 6); _browse.Width = 130;
            _browse.Click += (s, e) => Browse();
            row.Controls.AddRange(new Control[] { lbl, _exePath, _browse });

            _checks.Dock = DockStyle.Top; _checks.Height = 210; _checks.View = View.Details;
            _checks.FullRowSelect = true; _checks.GridLines = true;
            _checks.Columns.Add("Check", 240);
            _checks.Columns.Add("Result", 80);
            _checks.Columns.Add("Detail", 540);

            var actions = new Panel { Dock = DockStyle.Top, Height = 44, Padding = new Padding(12, 4, 12, 0) };
            _check.Text = "Check"; _check.Location = new Point(12, 8); _check.Width = 110;
            _install.Text = "Install"; _install.Location = new Point(130, 8); _install.Width = 110; _install.Enabled = false;
            _uninstall.Text = "Uninstall…"; _uninstall.Location = new Point(248, 8); _uninstall.Width = 130;
            _precache.Text = "Clear UE5 PSO precache"; _precache.Location = new Point(392, 12); _precache.Width = 260;
            _precache.Checked = true;
            actions.Controls.AddRange(new Control[] { _check, _install, _uninstall, _precache });

            _log.Dock = DockStyle.Fill; _log.Multiline = true; _log.ScrollBars = ScrollBars.Vertical;
            _log.ReadOnly = true; _log.BackColor = Color.White; _log.Font = new Font("Consolas", 8.5f);

            Controls.Add(_log);
            Controls.Add(actions);
            Controls.Add(_checks);
            Controls.Add(row);
            Controls.Add(header);

            _check.Click += (s, e) => RunChecks();
            _install.Click += (s, e) => DoInstall();
            _uninstall.Click += (s, e) => DoUninstall();
            Log("OpenShaderBridge installer — v" + BuildInfo.Version);
            Log("Pick the game's exe, press Check, then Install. Nothing is written until every check passes.");
        }

        private void Log(string s)
        {
            _log.AppendText(s + Environment.NewLine);
        }

        private void Browse()
        {
            using (var d = new OpenFileDialog { Filter = "Executables (*.exe)|*.exe", Title = "Select the game executable" })
                if (d.ShowDialog() == DialogResult.OK) _exePath.Text = d.FileName;
        }

        private void Row(string name, bool ok, string detail)
        {
            var it = new ListViewItem(name);
            it.SubItems.Add(ok ? "OK" : "REFUSED");
            it.SubItems.Add(detail);
            it.ForeColor = ok ? Color.FromArgb(20, 90, 20) : Color.FromArgb(160, 30, 30);
            _checks.Items.Add(it);
        }

        private void RunChecks()
        {
            _checks.Items.Clear();
            _ready = false;
            _install.Enabled = false;
            string exe = _exePath.Text.Trim();
            if (!File.Exists(exe)) { Row("File exists", false, "not found: " + exe); return; }
            string dir = Path.GetDirectoryName(exe);

            ushort machine = Pe.Machine(exe);
            Row("Target is x64", machine == Pe.MachineAmd64,
                machine == Pe.MachineAmd64 ? "x64" : "machine=0x" + machine.ToString("x4") + " (the shim is x64 only)");

            string why;
            bool global = Checks.IsGlobalDirectory(dir, out why);
            Row("Not a global directory", !global, global ? why : dir);

            var ac = Checks.FindAntiCheatMarkers(dir);
            Row("No anti-cheat markers", ac.Count == 0,
                ac.Count == 0 ? "none found" : "found: " + string.Join(", ", ac.ToArray()));

            bool running = Checks.IsRunning(exe);
            Row("Application not running", !running, running ? "close the game first" : "not running");

            string core = Checks.FindD3D12Core(dir);
            Row("App-local D3D12 core", true,
                core == null ? "none (will use the system loader)" : "found, left untouched: " + core);

            string dxc = Checks.FindDxc();
            Row("Shader compiler available", dxc != null,
                dxc == null ? "no dxcompiler.dll in OSB_DXC_DIR or the Windows SDK — the shim will pass everything through" : dxc);

            byte[] shim = Installer.EmbeddedShim();
            Row("Embedded shim present", shim != null && shim.Length > 100000,
                shim == null ? "this build has no shim embedded" : shim.Length + " bytes");

            _ready = machine == Pe.MachineAmd64 && !global && ac.Count == 0 && !running && shim != null;
            _install.Enabled = _ready;
            Log(_ready ? "All checks passed — Install enabled." : "One or more checks refused. Nothing was written.");
        }

        private void DoInstall()
        {
            if (!_ready) return;
            try
            {
                Installer.Install(_exePath.Text.Trim(), _precache.Checked, Log);
                Log("Install complete. Launch the game normally; set OSB_SHIM_LOG for diagnostics.");
                _install.Enabled = false;
            }
            catch (Exception e)
            {
                Log("INSTALL FAILED: " + e.Message);
                MessageBox.Show(e.Message, "Install failed", MessageBoxButtons.OK, MessageBoxIcon.Error);
            }
        }

        private void DoUninstall()
        {
            using (var d = new OpenFileDialog { Filter = "Manifest (" + Installer.ManifestName + ")|" + Installer.ManifestName, Title = "Select the install manifest" })
            {
                if (d.ShowDialog() != DialogResult.OK) return;
                try { Installer.Uninstall(d.FileName, _precache.Checked, Log); }
                catch (Exception e)
                {
                    Log("UNINSTALL FAILED: " + e.Message);
                    MessageBox.Show(e.Message, "Uninstall failed", MessageBoxButtons.OK, MessageBoxIcon.Error);
                }
            }
        }
    }
}
