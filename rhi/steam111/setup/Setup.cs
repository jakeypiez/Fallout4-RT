using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Reflection;
using System.Security.Cryptography;
using System.Text;
using System.Text.RegularExpressions;

[assembly: AssemblyTitle("Fallout 4 RT Setup")]
[assembly: AssemblyProduct("Fallout 4 RT for Steam 1.11.240.0")]
[assembly: AssemblyVersion("0.3.1.0")]

namespace Fallout4RT {
    internal sealed class Setup {
        internal const string Version = "0.3.1";
        const string ExeHash = "FDCEF37AC1230AF6D0B0050EB2142B139EF3A867B37B9211FB6EDFCC646072F8";
        const string ArchiveHash = "6FECBD744F0F3235DEA45DDA4C259ABD90FB599897ECB04226C9916A723889D3";
        // The loader is always last in on install and first out on removal.
        static readonly string[] Files = {
            "f4rhi.dll", "nvngx_dlss.dll", "nvngx_dlssd.dll", "nvngx_dlssg.dll",
            "f4rhi.ini", "f4rhi_shaders.bin", "X3DAudio1_7.dll"
        };
        const string Shader = "f4rhi_shaders.bin";
        readonly string game, prefs, state, receipt;
        readonly Action<int, string> progress;
        static readonly Encoding Bytes = Encoding.GetEncoding(28591);
        static readonly Regex Display = new Regex(@"(?ims)^(?:\xEF\xBB\xBF)?\[Display\][ \t]*\r?\n.*?(?=^\[|\z)");
        readonly Dictionary<string,string> values;
        internal Setup(string folder, string preferences, string data, int width, int height, Action<int,string> report) {
            if (String.IsNullOrWhiteSpace(folder)) throw new IOException("Select the folder containing Fallout4.exe.");
            game = Path.GetFullPath(folder.Trim().Trim('"')).TrimEnd('\\');
            prefs = preferences;
            progress = report;
            using (var sha = SHA256.Create()) {
                string id = Hex(sha.ComputeHash(Encoding.UTF8.GetBytes(game.ToUpperInvariant()))).Substring(0, 20);
                state = Path.Combine(data, "Fallout4-RT", "Steam111", id);
            }
            receipt = Path.Combine(state,"installed.txt");
            values = new Dictionary<string,string> {
                {"bComputeShaderDeferredTiledLighting","0"}, {"sAntiAliasing","TAA"},
                {"bBorderless","1"}, {"bFull Screen","0"}, {"iSize W",width.ToString()},
                {"iSize H",height.ToString()}, {"iPresentInterval","0"}
            };
        }
        internal static string Licenses() {
            using (var s = Assembly.GetExecutingAssembly().GetManifestResourceStream("licenses"))
            using (var reader = new StreamReader(s)) return Regex.Replace(reader.ReadToEnd(), @"\r?\n", "\r\n");
        }
        static string Hex(byte[] bytes) { return BitConverter.ToString(bytes).Replace("-", ""); }
        static string Hash(string file) {
            using (var sha = SHA256.Create())
            using (var s = File.OpenRead(file)) return Hex(sha.ComputeHash(s));
        }
        static void Must(bool ok, string why) { if (!ok) throw new IOException(why); }
        string InGame(string name) { return Path.Combine(game, name); }
        string Record(string name) { return Path.Combine(state, name); }
        static void Closed() {
            foreach (string name in new[] {"Fallout4","Fallout4Launcher"})
                Must(Process.GetProcessesByName(name).Length == 0, "Close Fallout 4 and its launcher before continuing.");
        }
        void CheckInstall() {
            Closed();
            Must(File.Exists(InGame("Fallout4.exe")), "Choose the Steam folder containing Fallout4.exe, not its Data folder.");
            Must(Hash(InGame("Fallout4.exe")) == ExeHash, "This version supports only the original Steam Fallout4.exe 1.11.240.0.");
            string archive = InGame(@"Data\Fallout4 - Shaders.ba2");
            Must(File.Exists(archive) && Hash(archive) == ArchiveHash, "Restore the original Steam 1.11.240.0 shader archive first.");
            Must(!File.Exists(receipt), "Already installed. Use Remove to uninstall this version first.");
            foreach (string name in Files) Must(!File.Exists(InGame(name)) && !Directory.Exists(InGame(name)),
                name + " already exists. Setup will not overwrite another mod or a manual installation.");
            Must(File.Exists(prefs), "Start the Steam launcher once to create Fallout4Prefs.ini, then close it and retry.");
            Must((File.GetAttributes(prefs) & (FileAttributes.ReadOnly | FileAttributes.ReparsePoint)) == 0,
                "Fallout4Prefs.ini must be a writable regular file. Check your mod manager or cloud settings.");
        }
        // Match ASCII keys in a single display section and keep all other bytes intact.
        static string Section(string ini) {
            Must(ini.IndexOf('\0') < 0, "Unsupported preferences encoding.");
            var matches = Display.Matches(ini);
            Must(matches.Count == 1, "Expected one [Display] section in Fallout4Prefs.ini.");
            return matches[0].Value;
        }
        static Regex Setting(string key) {
            return new Regex(@"(?im)^[ \t]*" + Regex.Escape(key) + @"[ \t]*=[^\r\n]*(?:\r?\n|$)");
        }
        static string Line(string section, Regex rx) {
            Must(rx.Matches(section).Count <= 1, "Duplicate graphics settings in Fallout4Prefs.ini. Resolve duplicates first.");
            return rx.Match(section).Value;
        }
        string Edit(string ini, string original, string applied) {
            string section = Section(ini);
            string nl = section.Contains("\r\n") ? "\r\n" : "\n";
            foreach (var item in values) {
                var rx = Setting(item.Key);
                string current = Line(section, rx);
                string replacement = item.Key + "=" + item.Value + nl;
                if (original != null) {
                    if (current != Line(Section(applied), rx)) continue; // respect later edits
                    replacement = Line(Section(original), rx);
                }
                if (current.Length == 0) {
                    if (!section.EndsWith("\n")) section += nl;
                    section += replacement;
                }
                else section = rx.Replace(section, delegate(Match m) { return replacement; }, 1);
            }
            return Display.Replace(ini, delegate(Match m) { return section; }, 1);
        }
        void WritePrefs(string before, string after) {
            if (before == after) return;
            Must(Read(prefs) == before, "Display preferences changed while setup was open. Retry after closing the launcher.");
            string temp = prefs + "." + Guid.NewGuid().ToString("N") + ".tmp";
            try {
                File.WriteAllBytes(temp, Bytes.GetBytes(after));
                File.Replace(temp, prefs, null);
            } finally { if (File.Exists(temp)) File.Delete(temp); }
        }
        static string Read(string path) { return Bytes.GetString(File.ReadAllBytes(path)); }
        static void Extract(string folder) {
            using (var stream = Assembly.GetExecutingAssembly().GetManifestResourceStream("payload"))
            using (var zip = new ZipArchive(stream, ZipArchiveMode.Read)) {
                foreach (var entry in zip.Entries) {
                    string dest = Path.GetFullPath(Path.Combine(folder, entry.FullName));
                    Must(dest.StartsWith(folder + "\\",StringComparison.OrdinalIgnoreCase), "Invalid setup entry.");
                    if (entry.Name.Length == 0) continue;
                    Directory.CreateDirectory(Path.GetDirectoryName(dest));
                    entry.ExtractToFile(dest);
                }
            }
        }
        void Prepare(string root) {
            string tools = Path.Combine(root, "tools");
            string work = Path.Combine(root, "cache");
            Directory.CreateDirectory(work);
            var start = new ProcessStartInfo(Path.Combine(tools, @"python\python.exe")) {
                WorkingDirectory = tools, UseShellExecute = false, CreateNoWindow = true,
                Arguments = "-I -B -u prepare.py \"" + game + "\" \"" + work + "\"",
                RedirectStandardOutput = true, RedirectStandardError = true,
                StandardOutputEncoding = Encoding.UTF8, StandardErrorEncoding = Encoding.UTF8
            };
            // Use only the private tool directory and Windows system libraries.
            start.EnvironmentVariables["PATH"] = Path.Combine(tools, "python") + ";" + Environment.SystemDirectory;
            using (var proc = Process.Start(start)) {
                var errors = proc.StandardError.ReadToEndAsync();
                using (var log = new StreamWriter(Record("setup.log"), false, Encoding.UTF8)) {
                    string line;
                    while ((line = proc.StandardOutput.ReadLine()) != null) {
                        log.WriteLine(line);
                        var m = Regex.Match(line, @"^@(\d+) (.+)$");
                        if (m.Success) progress(Int32.Parse(m.Groups[1].Value),m.Groups[2].Value);
                        var count = Regex.Match(line, @"^\s*(\d+) of 2026 compiles");
                        if (count.Success) progress(40 + Int32.Parse(count.Groups[1].Value) * 36 / 2026,
                            "Preparing shaders   " + count.Groups[1].Value + " / 2,026");
                    }
                    proc.WaitForExit();
                    log.WriteLine(errors.Result);
                    Must(proc.ExitCode == 0, "Shader preparation failed. See " + Record("setup.log"));
                }
            }
            File.Move(Path.Combine(work, Shader), Path.Combine(root, "app", Shader));
        }
        internal string Install() {
            progress(2, "Checking the Steam installation");
            CheckInstall();
            string before = Read(prefs), after = Edit(before,null,null);
            Directory.CreateDirectory(state);
            string temp = Path.Combine(Path.GetTempPath(),"F4RT-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(temp);
            try {
                progress(5, "Unpacking the renderer and shader tools");
                Extract(temp);
                Prepare(temp);
                progress(93, "Backing up display preferences");
                CheckInstall();
                Must(Read(prefs) == before, "Fallout4Prefs.ini changed. Please run setup again.");
                var source = Files.Select(n => Path.Combine(temp,"app",n)).ToArray();
                var hashes = source.Select(Hash).ToArray();
                File.WriteAllBytes(Record("original.ini"), Bytes.GetBytes(before));
                File.WriteAllBytes(Record("applied.ini"), Bytes.GetBytes(after));
                File.WriteAllText(Record("licenses.txt"), Licenses());
                var installed = new List<string>();
                bool edited = false;
                try {
                    progress(96, "Installing the runtime");
                    WritePrefs(before,after);
                    edited = true;
                    for (int i = 0; i < Files.Length; i++) {
                        string dest = InGame(Files[i]);
                        File.Copy(source[i], dest, false);
                        installed.Add(dest);
                        Must(Hash(dest) == hashes[i], "Verification failed for " + Files[i]);
                    }
                    File.WriteAllLines(Record("pending.txt"), hashes);
                    File.Move(Record("pending.txt"), receipt);
                } catch {
                    installed.Reverse();
                    foreach (var file in installed) File.Delete(file);
                    if (edited) WritePrefs(after,before);
                    throw;
                }
            } finally {
                try { Directory.Delete(temp, true); } catch (IOException) {} catch (UnauthorizedAccessException) {}
            }
            return "Installed. Start Fallout 4 through Steam and choose Play.";
        }
        internal string Remove() {
            Closed();
            progress(8, "Checking the files installed by setup");
            Must(File.Exists(receipt), "No setup installation found here. This tool leaves manual installations alone.");
            var hashes = File.ReadAllLines(receipt);
            Must(hashes.Length == Files.Length, "Incomplete installation record.");
            var remove = new List<string>();
            var keep = new List<string>();
            for (int i = Files.Length - 1; i >= 0; i--) {
                string file = InGame(Files[i]);
                if (!File.Exists(file)) continue;
                if ((File.GetAttributes(file) & FileAttributes.ReparsePoint) != 0 || Hash(file) != hashes[i]) {
                    Must(i != Files.Length-1, "Another loader replaced this one. Check X3DAudio1_7.dll before removing the renderer.");
                    keep.Add(Files[i]);
                } else remove.Add(file);
            }
            string before = File.Exists(prefs) ? Read(prefs) : null;
            string after = before == null ? null : Edit(before, Read(Record("original.ini")), Read(Record("applied.ini")));
            progress(62, "Restoring the previous display settings");
            Closed();
            if (before != null) {
                Must((File.GetAttributes(prefs) & (FileAttributes.ReadOnly | FileAttributes.ReparsePoint)) == 0,
                    "Restore a writable Fallout4Prefs.ini before removing this installation.");
                WritePrefs(before,after);
            }
            foreach (var file in remove) File.Delete(file);
            File.Delete(receipt);
            return keep.Count == 0 ? "Removed. Your saves are untouched." : "Removed. Kept changed files: " + String.Join(", ",keep);
        }
    }
}
