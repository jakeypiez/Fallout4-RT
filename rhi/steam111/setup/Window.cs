using System;
using System.Diagnostics;
using System.Drawing;
using System.IO;
using System.Linq;
using System.Text.RegularExpressions;
using System.Threading;
using System.Threading.Tasks;
using System.Windows.Forms;
using Microsoft.Win32;

namespace Fallout4RT {
    internal class Window : Form {
        readonly Color ink = Color.FromArgb(16,44,54);
        readonly Color sea = Color.FromArgb(0,99,91);
        readonly TextBox folder = new TextBox();
        readonly CheckBox terms = new CheckBox();
        readonly ProgressBar bar = new ProgressBar();
        readonly Label status = new Label();
        readonly Button install = new Button(), remove = new Button(), browse = new Button();
        bool working;
        protected override void OnPaintBackground(PaintEventArgs e) {
            base.OnPaintBackground(e);
            using (var b = new SolidBrush(ink))
                e.Graphics.FillRectangle(b,0,0,ClientSize.Width,(int)Math.Round(ClientSize.Width * 105.0 / 654));
        }
        void UpdateButton() {
            install.Enabled = terms.Checked && !working;
            install.BackColor = install.Enabled ? sea : Color.FromArgb(222,232,231);
            install.FlatAppearance.BorderColor = install.Enabled ? sea : Color.FromArgb(194,211,210);
        }
        static string FindGame() {
            string steam = Registry.GetValue(@"HKEY_CURRENT_USER\Software\Valve\Steam","SteamPath","") as string;
            if (String.IsNullOrEmpty(steam)) steam = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ProgramFilesX86),"Steam");
            const string sub = @"steamapps\common\Fallout 4";
            string first = Path.Combine(steam,sub);
            if (File.Exists(Path.Combine(first,"Fallout4.exe"))) return Path.GetFullPath(first);
            try {
                foreach (string line in File.ReadLines(Path.Combine(steam,@"steamapps\libraryfolders.vdf"))) {
                    var m = Regex.Match(line, "\"path\"\\s+\"([^\"]+)\"", RegexOptions.IgnoreCase);
                    if (!m.Success) continue;
                    string dir = Path.Combine(m.Groups[1].Value.Replace(@"\\",@"\"),sub);
                    if (File.Exists(Path.Combine(dir,"Fallout4.exe"))) return dir;
                }
            } catch (IOException) {} catch (UnauthorizedAccessException) {}
            return "";
        }
        void Add(Control c, string text, int x, int y, int w, int h) {
            c.Text = text;
            c.SetBounds(x,y,w,h);
            Controls.Add(c);
        }
        void TextLine(string text, int x,int y,int w,int h,float size,Color color, bool bold) {
            var l = new Label { Font = new Font("Segoe UI",size, bold ? FontStyle.Bold : FontStyle.Regular),
                ForeColor = color, BackColor = y < 108 ? ink : BackColor };
            Add(l,text,x,y,w,h);
        }
        void ActionButton(Button btn, string label,int x,int y, int width,bool primary) {
            btn.FlatStyle = FlatStyle.Flat;
            btn.FlatAppearance.BorderColor = primary ? sea : Color.FromArgb(189,205,204);
            btn.BackColor = primary ? sea : Color.White;
            btn.ForeColor = primary ? Color.White : ink;
            btn.Cursor = Cursors.Hand;
            btn.Font = new Font("Segoe UI",10,FontStyle.Bold);
            Add(btn,label,x,y,width,38);
        }
        internal Window() {
            SuspendLayout();
            AutoScaleDimensions = new SizeF(96,96);
            AutoScaleMode = AutoScaleMode.Dpi;
            Font = new Font("Segoe UI",10);
            Text = "Fallout 4 RT  •  Setup " + Setup.Version;
            Icon = Icon.ExtractAssociatedIcon(Application.ExecutablePath);
            BackColor = Color.FromArgb(246,249,248);
            ForeColor = ink;
            FormBorderStyle = FormBorderStyle.FixedSingle;
            MaximizeBox = false;
            StartPosition = FormStartPosition.CenterScreen;
            ClientSize = new Size(654,527);
            TextLine("STEAM   /   1.11.240.0       +       WINDOWS x64",28,18,590,22,9,Color.FromArgb(123,226,205),true);
            TextLine("Fallout 4 RT",25,37,340,53,27,Color.White,true);
            TextLine("EXPERIMENTAL    " + Setup.Version,452,59,190,26,10,Color.FromArgb(255,212,130),true);
            TextLine("Fallout 4 game folder",28,123,590,25,11,ink,true);
            folder.Font = new Font("Segoe UI",10);
            Add(folder,FindGame(),30,157,484,29);
            ActionButton(browse,"Browse…",526,150,98,false);
            browse.Click += delegate {
                using(var dialog = new OpenFileDialog {Title="Select Fallout4.exe", Filter="Fallout 4|Fallout4.exe", CheckFileExists=true}) {
                    if (Directory.Exists(folder.Text)) dialog.InitialDirectory = folder.Text;
                    if (dialog.ShowDialog(this) == DialogResult.OK) folder.Text = Path.GetDirectoryName(dialog.FileName);
                }
            };
            TextLine("Setup uses your game files to prepare 2,016 shaders locally. Allow a few minutes. It installs the renderer, backs up your preferences and sets borderless desktop resolution with a 120 FPS cap.",28,204,600,68,10,ink,false);
            TextLine("Close the game and launcher first. Keep this installer for removal.",28,274,600,28,10,ink,true);
            var link = new LinkLabel { LinkColor=sea, ActiveLinkColor=sea, VisitedLinkColor=sea };
            Add(link,"View licenses and credits  ·  NVIDIA RTX™ DLSS and DirectX Shader Compiler",29,310,604,26);
            link.LinkClicked += delegate {
                using (var dialog = new Form {Text="Licenses and credits", StartPosition=FormStartPosition.CenterParent, Size=new Size(780,560)}) {
                    dialog.Controls.Add(new TextBox {Dock=DockStyle.Fill, Multiline=true, ReadOnly=true, ScrollBars=ScrollBars.Vertical,
                        Font=new Font("Segoe UI",10), Text=Setup.Licenses(), SelectionStart=0, SelectionLength=0});
                    dialog.ShowDialog(this);
                }
            };
            Add(terms,"I agree to the included third-party license terms.",30,338,585,27);
            terms.CheckedChanged += delegate { UpdateButton(); };
            Add(bar,"",30,379,594,8);
            Add(status,"Ready to check your installation.",28,398,598,51);
            ActionButton(remove,"Remove",30,459,115,false);
            ActionButton(install,"Install Fallout 4 RT",401,459,223,true);
            UpdateButton();
            install.Click += delegate { Start(false); };
            remove.Click += delegate {
                if (MessageBox.Show(this,"Remove files installed by this setup and restore unchanged display settings?",
                    "Remove Fallout 4 RT",MessageBoxButtons.YesNo,MessageBoxIcon.Question) == DialogResult.Yes) Start(true);
            };
            FormClosing += delegate(object sender, FormClosingEventArgs e) { if (working && e.CloseReason == CloseReason.UserClosing) e.Cancel = true; };
            ResumeLayout(true);
        }
        void Report(int pct, string message) {
            if (InvokeRequired) { BeginInvoke(new Action<int,string>(Report),pct,message); return; }
            bar.Value = pct;
            status.Text = message;
        }
        async void Start(bool removing) {
            working = true;
            folder.Enabled = terms.Enabled = browse.Enabled = remove.Enabled = false;
            UpdateButton();
            try {
                string prefs = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.MyDocuments),@"My Games\Fallout4\Fallout4Prefs.ini");
                var display = Screen.PrimaryScreen.Bounds;
                var job = new Setup(folder.Text,prefs,Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
                    display.Width,display.Height,Report);
                string result = await Task.Run(() => removing ? job.Remove() : job.Install());
                Report(100,result);
                terms.Checked = false;
                MessageBox.Show(this,result,"Fallout 4 RT",MessageBoxButtons.OK,MessageBoxIcon.Information);
            } catch (Exception e) {
                Report(0,"Setup stopped. Check the message and try again.");
                MessageBox.Show(this,e.Message,"Fallout 4 RT",MessageBoxButtons.OK,MessageBoxIcon.Warning);
            } finally {
                working = false;
                folder.Enabled = terms.Enabled = browse.Enabled = remove.Enabled = true;
                UpdateButton();
            }
        }
        [STAThread]
        static void Main() {
            bool first;
            using(var mutex = new Mutex(true, @"Local\Fallout4RTSetup", out first)) {
                Application.EnableVisualStyles();
                Application.SetCompatibleTextRenderingDefault(false);
                if (!first) { MessageBox.Show("Setup is already running."); return; }
                Application.Run(new Window());
            }
        }
    }
}
