// N64 Mod&TextFinder - herramienta aparte de N64RecompStudio.
// romhacking.net protege sus paginas con un desafio de Cloudflare, asi que el programa
// no lee ni descarga de la web: abre la busqueda del juego en el navegador, el usuario
// descarga a su carpeta de Descargas y el programa encuentra alli los parches, decide a
// que juego pertenecen, los mueve a mods/<GAMEID>/ y descomprime los archivos comprimidos.
//
// GAMEID = el mismo que usa N64RecompStudio (src/RomAnalyzer.cpp readHeader + sanitizeId de
// src/main.cpp): ROM normalizada a big-endian (.z64), 4 caracteres en 0x3B sin espacios/nulos
// finales ("N64X" si queda vacio) y solo letras y numeros ("N64PORT" si queda vacio).
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Text;
using System.Text.RegularExpressions;
using System.Threading;
using System.Drawing;
using System.Runtime.InteropServices;
using System.Windows.Forms;

static class Program
{
    [STAThread]
    static void Main()
    {
        Application.EnableVisualStyles();
        Application.SetCompatibleTextRenderingDefault(false);
        Application.Run(new MainForm());
    }
}

class RomInfo
{
    public string Path, Title, Id = "", Crc = "", RawCrc = "";
    public long Size, Ticks;
    public string Label { get { return (Id.Length > 0 ? Id : "????") + "  -  " + Title; } }
}

static class Rom
{
    static readonly uint[] Table = MakeTable();
    static uint[] MakeTable()
    {
        var t = new uint[256];
        for (uint i = 0; i < 256; i++)
        {
            uint c = i;
            for (int k = 0; k < 8; k++) c = (c & 1) != 0 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[i] = c;
        }
        return t;
    }

    public static uint Crc32(byte[] d, int off, int len)
    {
        uint c = 0xFFFFFFFFu;
        for (int i = off; i < off + len; i++) c = Table[(c ^ d[i]) & 0xFF] ^ (c >> 8);
        return c ^ 0xFFFFFFFFu;
    }

    // Igual que RomAnalyzer::normalize: devuelve false si no es una ROM de N64.
    public static bool Normalize(byte[] d)
    {
        if (d.Length < 64) return false;
        if (d[0] == 0x80 && d[1] == 0x37 && d[2] == 0x12 && d[3] == 0x40) return true;
        if (d[0] == 0x37 && d[1] == 0x80 && d[2] == 0x40 && d[3] == 0x12)
        {
            for (int i = 0; i + 1 < d.Length; i += 2) { byte t = d[i]; d[i] = d[i + 1]; d[i + 1] = t; }
            return true;
        }
        if (d[0] == 0x40 && d[1] == 0x12 && d[2] == 0x37 && d[3] == 0x80)
        {
            for (int i = 0; i + 3 < d.Length; i += 4)
            {
                byte a = d[i], b = d[i + 1]; d[i] = d[i + 3]; d[i + 1] = d[i + 2]; d[i + 2] = b; d[i + 3] = a;
            }
            return true;
        }
        return false;
    }

    // Igual que readHeader (0x3B, 4 bytes) + sanitizeId de main.cpp.
    public static string GameId(byte[] z64)
    {
        string raw = Encoding.ASCII.GetString(z64, 0x3B, 4).TrimEnd(' ', '\0');
        if (raw.Length == 0) raw = "N64X";
        string id = new string(raw.Where(c => c < 128 && char.IsLetterOrDigit(c)).ToArray());
        return id.Length == 0 ? "N64PORT" : id;
    }

    public static void Fill(RomInfo r)
    {
        byte[] d = File.ReadAllBytes(r.Path);
        r.RawCrc = Crc32(d, 0, d.Length).ToString("X8");
        if (!Normalize(d)) { r.Id = ""; r.Crc = r.RawCrc; return; }
        r.Id = GameId(d);
        r.Crc = Crc32(d, 0, d.Length).ToString("X8");
    }
}

class MainForm : Form
{
    static readonly string[] RomExts = { ".z64", ".n64", ".v64" };
    static readonly string[] ModExts = { ".zip", ".7z", ".rar", ".ips", ".bps", ".ups", ".xdelta", ".aps", ".ppf" };
    static readonly string[] ArchiveExts = { ".zip", ".7z", ".rar" };
    const string NoGame = "(no mover)";

    string rootDir, romsDir, modsDir, downloadsDir, urlTemplate, indexPath;
    ListView list = new ListView(), files = new ListView();
    Label filesHeader = new Label();
    TextBox filter = new TextBox();
    Label status = new Label();
    List<RomInfo> games = new List<RomInfo>();
    volatile bool indexReady;
    FileSystemWatcher watcher;
    RomInfo lastSearch; DateTime lastSearchAt;   // ultimo juego buscado en el navegador

    public MainForm()
    {
        Text = "N64 Mod&TextFinder";
        Width = 1280; Height = 720;
        StartPosition = FormStartPosition.CenterScreen;

        rootDir = FindRoot();
        romsDir = Path.Combine(rootDir, "roms");
        modsDir = Path.Combine(rootDir, "mods");
        indexPath = Path.Combine(modsDir, "rom_index.tsv");
        Directory.CreateDirectory(modsDir);
        LoadConfig();

        var top = new FlowLayoutPanel { Dock = DockStyle.Top, Height = 38, Padding = new Padding(4) };
        filterLbl = new Label { Text = "Filtrar:", AutoSize = true, Padding = new Padding(0, 6, 0, 0) }; top.Controls.Add(filterLbl);
        filter.Width = 150; filter.TextChanged += (s, e) => Fill();
        top.Controls.Add(filter);
        searchBtn = Btn("Buscar en romhacking.net", OpenSearch); top.Controls.Add(searchBtn);
                srcBox = new ComboBox { DropDownStyle = ComboBoxStyle.DropDownList, Width = 185 };
        srcBox.Items.AddRange(new object[] { "romhacking.net (Mods)", "GBAtemp (Buscar Texturas HD)", "Emulation Wiki (Catálogo HD)", "EvilGames (Packs Reloaded)" });
        srcBox.SelectedIndex = 0;
        srcBox.SelectedIndexChanged += (s, e) => { sourceMode = srcBox.SelectedIndex; UpdateSearchButtonText(); };
        top.Controls.Add(srcBox);
        scanBtn = Btn("Buscar mods en Descargas", ScanDownloads); top.Controls.Add(scanBtn);
        folderBtn = Btn("Abrir carpeta del mod", OpenModFolder); top.Controls.Add(folderBtn);
        reloadBtn = Btn("Recargar", (s, e) => StartIndex()); top.Controls.Add(reloadBtn);
        themeBtn = Btn(darkMode ? "Modo Día" : "Modo Oscuro", (s, e) => { darkMode = !darkMode; SaveUiConfig(); ApplyTheme(); ApplyLanguage();
        ApplyLanguage(); });
        top.Controls.Add(themeBtn);
        langBtn = Btn(englishMode ? "Español" : "English", (s, e) => { englishMode = !englishMode; SaveUiConfig(); ApplyLanguage(); });
        top.Controls.Add(langBtn);

        list.Dock = DockStyle.Fill; list.View = View.Details; list.FullRowSelect = true; list.HideSelection = false;
        list.Columns.Add("Juego", 330); list.Columns.Add("Game ID", 70); list.Columns.Add("Mods", 50);
        list.DoubleClick += OpenSearch;
        list.SelectedIndexChanged += (s, e) => ShowFiles();

        files.Dock = DockStyle.Fill; files.View = View.Details; files.FullRowSelect = true;
        files.Columns.Add("Tipo", 95); files.Columns.Add("Mod", 300); files.Columns.Add("Idioma", 80); files.Columns.Add("Fecha", 110);
        files.DoubleClick += (s, e) => { if (files.SelectedItems.Count > 0) OpenUrl((string)files.SelectedItems[0].Tag); };
        filesHeader.Dock = DockStyle.Top; filesHeader.Height = 22; filesHeader.Padding = new Padding(4, 4, 0, 0);

        var split = new SplitContainer { Dock = DockStyle.Fill, SplitterDistance = 480 };
        split.Panel1.Controls.Add(list);
        split.Panel2.Controls.Add(files); split.Panel2.Controls.Add(filesHeader);

        status.Dock = DockStyle.Bottom; status.Height = 44; status.Padding = new Padding(4);
        Controls.Add(split); Controls.Add(top); Controls.Add(status);

        SetupDarkListHeaders(list); SetupDarkListHeaders(files);
        ApplyTheme();
        ApplyLanguage();
        StartIndex();
        StartWatcher();
    }

        bool darkMode = true;
    Button themeBtn;

    [DllImport("dwmapi.dll")]
    static extern int DwmSetWindowAttribute(IntPtr hwnd, int attr, ref int attrValue, int attrSize);

        bool englishMode = false;
    string lastStatusExtra = "";
    Label filterLbl;
    Button searchBtn, scanBtn, folderBtn, reloadBtn, langBtn;
    ComboBox srcBox;

    void SaveUiConfig()
    {
        try
        {
            string cfg = Path.Combine(modsDir, "modfinder.ini");
            var lines = File.Exists(cfg)
                ? File.ReadAllLines(cfg, Encoding.UTF8).Where(l => !l.TrimStart().StartsWith("tema=") && !l.TrimStart().StartsWith("idioma=")).ToList()
                : new List<string>();
            lines.Add("tema=" + (darkMode ? "oscuro" : "dia"));
            lines.Add("idioma=" + (englishMode ? "en" : "es"));
            File.WriteAllLines(cfg, lines, Encoding.UTF8);
        }
        catch { }
    }

    void UpdateSearchButtonText()
    {
        if (searchBtn == null) return;
        string[] lblEs = { "Buscar en romhacking.net", "Buscar en GBAtemp HD", "Abrir Emulation Wiki HD", "Abrir EvilGames HD" };
        string[] lblEn = { "Search on romhacking.net", "Search GBAtemp HD", "Open Emulation Wiki HD", "Open EvilGames HD" };
        int idx = Math.Max(0, Math.Min(3, sourceMode));
        searchBtn.Text = englishMode ? lblEn[idx] : lblEs[idx];
    }

    void ApplyLanguage()
    {
        if (filterLbl != null) filterLbl.Text = englishMode ? "Filter:" : "Filtrar:";
        if (scanBtn != null) scanBtn.Text = englishMode ? "Scan Downloads for mods" : "Buscar mods en Descargas";
        if (folderBtn != null) folderBtn.Text = englishMode ? "Open mod folder" : "Abrir carpeta del mod";
        if (reloadBtn != null) reloadBtn.Text = englishMode ? "Reload" : "Recargar";
        if (themeBtn != null) themeBtn.Text = englishMode ? (darkMode ? "Light Mode" : "Dark Mode") : (darkMode ? "Modo Día" : "Modo Oscuro");
        if (langBtn != null) langBtn.Text = englishMode ? "Español" : "English";

        if (srcBox != null)
        {
            int cur = srcBox.SelectedIndex;
            srcBox.Items.Clear();
            if (englishMode)
                srcBox.Items.AddRange(new object[] { "romhacking.net (Mods)", "GBAtemp (Search HD Textures)", "Emulation Wiki (HD Catalog)", "EvilGames (Reloaded Packs)" });
            else
                srcBox.Items.AddRange(new object[] { "romhacking.net (Mods)", "GBAtemp (Buscar Texturas HD)", "Emulation Wiki (Catálogo HD)", "EvilGames (Packs Reloaded)" });
            srcBox.SelectedIndex = cur >= 0 ? cur : 0;
        }
        UpdateSearchButtonText();

        if (list.Columns.Count >= 3) list.Columns[0].Text = englishMode ? "Game" : "Juego";
        if (files.Columns.Count >= 4)
        {
            files.Columns[0].Text = englishMode ? "Type" : "Tipo";
            files.Columns[2].Text = englishMode ? "Language" : "Idioma";
            files.Columns[3].Text = englishMode ? "Date" : "Fecha";
        }
        ShowFiles();
        SetStatus(lastStatusExtra);
    }
    void SaveThemeConfig()
    {
        try
        {
            string cfg = Path.Combine(modsDir, "modfinder.ini");
            var lines = File.Exists(cfg) ? File.ReadAllLines(cfg, Encoding.UTF8).Where(l => !l.TrimStart().StartsWith("tema=")).ToList() : new List<string>();
            lines.Add("tema=" + (darkMode ? "oscuro" : "dia"));
            File.WriteAllLines(cfg, lines, Encoding.UTF8);
        }
        catch { }
    }

    void SetupDarkListHeaders(ListView lv)
    {
        lv.OwnerDraw = true;
        lv.DrawColumnHeader += (s, e) =>
        {
            Color hdrBg = darkMode ? Color.FromArgb(34, 38, 46) : SystemColors.Control;
            Color hdrFg = darkMode ? Color.FromArgb(230, 234, 240) : SystemColors.ControlText;
            Color border = darkMode ? Color.FromArgb(52, 58, 70) : SystemColors.ControlDark;
            using (var b = new SolidBrush(hdrBg)) e.Graphics.FillRectangle(b, e.Bounds);
            using (var p = new Pen(border)) e.Graphics.DrawLine(p, e.Bounds.Right - 1, e.Bounds.Top, e.Bounds.Right - 1, e.Bounds.Bottom);
            TextRenderer.DrawText(e.Graphics, e.Header.Text, lv.Font,
                new Rectangle(e.Bounds.X + 6, e.Bounds.Y, Math.Max(1, e.Bounds.Width - 8), e.Bounds.Height),
                hdrFg, TextFormatFlags.VerticalCenter | TextFormatFlags.Left | TextFormatFlags.EndEllipsis);
        };
        lv.DrawItem += (s, e) => { e.DrawDefault = true; };
        lv.DrawSubItem += (s, e) => { e.DrawDefault = true; };
    }

    void ApplyTheme()
    {
        if (themeBtn != null) themeBtn.Text = englishMode ? (darkMode ? "Light Mode" : "Dark Mode") : (darkMode ? "Modo Día" : "Modo Oscuro");
        try
        {
            int useDark = darkMode ? 1 : 0;
            if (DwmSetWindowAttribute(Handle, 20, ref useDark, sizeof(int)) != 0)
                DwmSetWindowAttribute(Handle, 19, ref useDark, sizeof(int));
        }
        catch { }

        Color bgMain  = darkMode ? Color.FromArgb(24, 26, 31) : SystemColors.Control;
        Color bgPanel = darkMode ? Color.FromArgb(30, 33, 40) : SystemColors.Window;
        Color bgBtn   = darkMode ? Color.FromArgb(44, 49, 59) : SystemColors.Control;
        Color bgInput = darkMode ? Color.FromArgb(37, 41, 50) : SystemColors.Window;
        Color fgMain  = darkMode ? Color.FromArgb(234, 236, 240) : SystemColors.ControlText;
        Color fgMuted = darkMode ? Color.FromArgb(170, 178, 192) : SystemColors.GrayText;
        Color brd     = darkMode ? Color.FromArgb(58, 64, 76) : SystemColors.ControlDark;

        BackColor = bgMain;
        ForeColor = fgMain;
        status.BackColor = bgMain;
        status.ForeColor = fgMuted;
        filesHeader.BackColor = bgMain;
        filesHeader.ForeColor = fgMain;

        Action<Control> styleCtrl = null;
        styleCtrl = (c) =>
        {
            if (c is FlowLayoutPanel || c is SplitContainer || c is SplitterPanel)
            {
                c.BackColor = bgMain;
                c.ForeColor = fgMain;
            }
            else if (c is Button)
            {
                var b = (Button)c;
                b.FlatStyle = FlatStyle.Flat;
                b.FlatAppearance.BorderColor = brd;
                b.FlatAppearance.BorderSize = 1;
                b.BackColor = bgBtn;
                b.ForeColor = fgMain;
            }
            else if (c is TextBox || c is ComboBox)
            {
                c.BackColor = bgInput;
                c.ForeColor = fgMain;
            }
            else if (c is ListView)
            {
                var lv = (ListView)c;
                lv.BackColor = bgPanel;
                lv.ForeColor = fgMain;
                lv.BorderStyle = BorderStyle.FixedSingle;
                lv.Invalidate();
            }
            else if (c is Label && c != status)
            {
                c.ForeColor = fgMain;
            }
            foreach (Control child in c.Controls) styleCtrl(child);
        };
        styleCtrl(this);
        Invalidate(true);
    }
    int sourceMode = 0;

    static string EvilGamesUrlFor(RomInfo g)
    {
        string baseE = "https://" + "evilgames.eu" + "/texture-packs";
        string id = (g.Id ?? "").ToUpperInvariant();
        string t  = (g.Title ?? "").ToLowerInvariant();
        if (id.StartsWith("NGE") || t.Contains("goldeneye")) return baseE + "/ge007-hd.htm";
        if (id.StartsWith("CZL") || t.Contains("ocarina"))   return baseE + "/oot-reloaded.htm";
        if (id.StartsWith("NZS") || t.Contains("majora"))    return baseE + "/mm-reloaded.htm";
        if (id.StartsWith("NSM") || t.Contains("mario 64"))  return baseE + "/sm64-reloaded.htm";
        if (id.StartsWith("NKT") || t.Contains("mario kart"))return baseE + "/mk64-reloaded.htm";
        if (id.StartsWith("NBK") || t.Contains("kazooie"))   return baseE + "/bk-reloaded.htm";
        if (id.StartsWith("NB7") || t.Contains("tooie"))     return baseE + "/bt-reloaded.htm";
        if (id.StartsWith("NAL") || t.Contains("smash"))     return baseE + "/ssb-reloaded.htm";
        if (id.StartsWith("NT3") || t.Contains("turok 3"))   return baseE + "/turok3-reloaded.htm";
        if (id.StartsWith("NRE") || t.Contains("resident"))  return baseE + "/re2-reloaded.htm";
        return baseE + ".htm";
    }
    Button Btn(string t, EventHandler h) { var b = new Button { Text = t, AutoSize = true }; b.Click += h; return b; }

    static string FindRoot()
    {
        var d = new DirectoryInfo(AppDomain.CurrentDomain.BaseDirectory);
        for (var cur = d; cur != null; cur = cur.Parent)
            if (Directory.Exists(Path.Combine(cur.FullName, "roms"))) return cur.FullName;
        return d.Parent != null ? d.Parent.FullName : d.FullName;
    }

    void LoadConfig()
    {
        downloadsDir = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.UserProfile), "Downloads");
        urlTemplate = "https://www.romhacking.net/?page=games&platform=N64&title={q}&perpage=50";
        string cfg = Path.Combine(modsDir, "modfinder.ini");
        if (!File.Exists(cfg))
        {
            File.WriteAllText(cfg,
                "; Configuracion de N64 Mod&TextFinder\r\n" +
                "; url: plantilla de busqueda, {q} se sustituye por el nombre del juego\r\n" +
                "url=" + urlTemplate + "\r\n" +
                "; descargas: carpeta donde el navegador guarda los archivos\r\n" +
                "descargas=" + downloadsDir + "\r\n", Encoding.UTF8);
            return;
        }
        foreach (var line in File.ReadAllLines(cfg))
        {
            int i = line.IndexOf('=');
            if (line.StartsWith(";") || i < 0) continue;
            string k = line.Substring(0, i).Trim().ToLowerInvariant(), v = line.Substring(i + 1).Trim();
            if (k == "url" && v.Contains("{q}")) urlTemplate = v;
            if (k == "descargas" && v.Length > 0) downloadsDir = v; if (k == "tema") darkMode = (v.ToLowerInvariant() != "dia"); if (k == "idioma") englishMode = (v.ToLowerInvariant() == "en");
        }
    }

    public static string CleanTitle(string file)
    {
        string n = Path.GetFileNameWithoutExtension(file);
        n = Regex.Replace(n, @"\s*[\(\[].*$", "");
        n = n.Replace("_s ", "'s ").Replace("_s", "'s").Replace('_', ' ');
        return n.Trim();
    }

    static string SafeDir(string s)
    {
        foreach (var c in Path.GetInvalidFileNameChars()) s = s.Replace(c, '_');
        return s.Trim().TrimEnd('.');
    }

    static bool IsMod(string path) { return ModExts.Contains(Path.GetExtension(path).ToLowerInvariant()); }
    static bool IsArchive(string path) { return ArchiveExts.Contains(Path.GetExtension(path).ToLowerInvariant()); }

    // Carpeta del juego = su Game ID (como N64RecompStudio). Sin ID valido, el titulo.
    string ModDir(RomInfo g) { return Path.Combine(modsDir, g.Id.Length > 0 ? g.Id : SafeDir(g.Title)); }

    // ---------- Indice de ROMs (Game ID + CRC32, en cache) ----------

    void StartIndex()
    {
        indexReady = false;
        var roms = Directory.Exists(romsDir)
            ? new DirectoryInfo(romsDir).GetFiles().Where(f => RomExts.Contains(f.Extension.ToLowerInvariant())).ToList()
            : new List<FileInfo>();
        var cache = new Dictionary<string, string[]>(StringComparer.OrdinalIgnoreCase);
        if (File.Exists(indexPath))
            foreach (var l in File.ReadAllLines(indexPath, Encoding.UTF8))
            {
                var p = l.Split('\t');
                if (p.Length == 6) cache[p[0]] = p;
            }
        var list0 = new List<RomInfo>();
        foreach (var f in roms)
        {
            var r = new RomInfo { Path = f.FullName, Title = CleanTitle(f.Name), Size = f.Length, Ticks = f.LastWriteTimeUtc.Ticks };
            string[] c;
            if (cache.TryGetValue(f.Name, out c) && c[1] == r.Size.ToString() && c[2] == r.Ticks.ToString())
            { r.Id = c[3]; r.Crc = c[4]; r.RawCrc = c[5]; }
            list0.Add(r);
        }
        games = list0.OrderBy(x => x.Title, StringComparer.OrdinalIgnoreCase).ToList();
        Fill();
        var todo = games.Where(r => r.Crc.Length == 0).ToList();
        if (todo.Count == 0) { IndexDone(); return; }

        SetStatus("Leyendo Game ID y CRC32 de " + todo.Count + " ROMs (solo la primera vez)...");
        ThreadPool.QueueUserWorkItem(_ =>
        {
            int n = 0;
            foreach (var r in todo)
            {
                try { Rom.Fill(r); } catch { r.Crc = "ERROR"; }
                if (++n % 10 == 0) { int k = n; BeginInvoke((Action)(() => SetStatus("Leyendo ROMs: " + k + " / " + todo.Count))); }
            }
            BeginInvoke((Action)IndexDone);
        });
    }

    void IndexDone()
    {
        var sb = new StringBuilder();
        foreach (var r in games)
            sb.Append(Path.GetFileName(r.Path)).Append('\t').Append(r.Size).Append('\t').Append(r.Ticks).Append('\t')
              .Append(r.Id).Append('\t').Append(r.Crc).Append('\t').Append(r.RawCrc).Append("\r\n");
        try { File.WriteAllText(indexPath, sb.ToString(), Encoding.UTF8); } catch { }
        indexReady = true;
        MigrateTitleFolders();
        OrganizeExisting();
        Fill();
        int shared = games.Where(g => g.Id.Length > 0).GroupBy(g => g.Id).Count(x => x.Count() > 1);
        SetStatus("Listo." + (shared > 0 ? "  " + shared + " Game ID compartidos por varias ROMs (comparten carpeta de mods)." : ""));
    }

    // Las primeras versiones usaban mods/<titulo>/: se pasan a mods/<GAMEID>/ sin sobrescribir nada.
    void MigrateTitleFolders()
    {
        foreach (var g in games)
        {
            if (g.Id.Length == 0) continue;
            string oldDir = Path.Combine(modsDir, SafeDir(g.Title)), newDir = ModDir(g);
            if (!Directory.Exists(oldDir) || string.Equals(oldDir, newDir, StringComparison.OrdinalIgnoreCase)) continue;
            try
            {
                if (!Directory.Exists(newDir)) { Directory.Move(oldDir, newDir); continue; }
                foreach (var f in Directory.GetFiles(oldDir))
                {
                    if (Path.GetFileName(f) == "LEEME.txt") { File.Delete(f); continue; }
                    File.Move(f, Unique(Path.Combine(newDir, Path.GetFileName(f))));
                }
                foreach (var d in Directory.GetDirectories(oldDir))
                    Directory.Move(d, Unique(Path.Combine(newDir, Path.GetFileName(d))));
                Directory.Delete(oldDir);
            }
            catch { /* se deja como estaba */ }
        }
    }

    static string Unique(string path)
    {
        if (!File.Exists(path) && !Directory.Exists(path)) return path;
        string dir = Path.GetDirectoryName(path), name = Path.GetFileNameWithoutExtension(path), ext = Path.GetExtension(path);
        for (int i = 2; ; i++)
        {
            string p = Path.Combine(dir, name + " (" + i + ")" + ext);
            if (!File.Exists(p) && !Directory.Exists(p)) return p;
        }
    }

    // ---------- Interfaz ----------

    void SetStatus(string extra)
    {
        lastStatusExtra = extra ?? "";
        if (englishMode)
        {
            string ex = lastStatusExtra
                   .Replace("Listo.", "Ready.")
                   .Replace("Game ID compartidos por varias ROMs (comparten carpeta de mods).", "Game IDs shared across multiple ROMs (share mod folder).")
                   .Replace("Leyendo Game ID y CRC32 de ", "Reading Game ID & CRC32 for ")
                   .Replace(" ROMs (solo la primera vez)...", " ROMs (first time only)...")
                   .Replace("Leyendo ROMs: ", "Reading ROMs: ")
                   .Replace("Buscando ", "Searching ")
                   .Replace(". Lo que descargues en 30 min ira a ", ". Anything downloaded in the next 30 min goes to ")
                   .Replace(" archivo(s) instalados en mods\\.", " file(s) installed in mods\\.")
                   .Replace("Nuevo archivo en Descargas: ", "New file in Downloads: ")
                   .Replace(" (usa \"Buscar mods en Descargas\" para asignarlo)", " (click \"Scan Downloads for mods\" to assign it)");
            status.Text = games.Count + " ROMs in " + romsDir + "  |  Mods in " + modsDir + "\\<GAMEID>" +
                          "  |  Downloads: " + downloadsDir + "\r\n" + ex;
            return;
        }
        status.Text = games.Count + " ROMs en " + romsDir + "  |  Mods en " + modsDir + "\\<GAMEID>" +
                      "  |  Descargas: " + downloadsDir + "\r\n" + (extra ?? "");
    }

    // Mods instalados: mods/<GAMEID>/<Tipo>/<mod>
    static IEnumerable<DirectoryInfo> ModEntries(string dir)
    {
        if (!Directory.Exists(dir)) return Enumerable.Empty<DirectoryInfo>();
        return TypeDirs.Select(t => new DirectoryInfo(Path.Combine(dir, t))).Where(d => d.Exists).SelectMany(d => d.GetDirectories());
    }

    static string ModInfo(DirectoryInfo mod, string key)
    {
        string p = Path.Combine(mod.FullName, "mod.txt");
        if (!File.Exists(p)) return "";
        foreach (var l in File.ReadAllLines(p, Encoding.UTF8))
            if (l.StartsWith(key + "=")) return l.Substring(key.Length + 1);
        return "";
    }

    void Fill()
    {
        var sel = Selected(false);
        list.BeginUpdate(); list.Items.Clear();
        string f = filter.Text.Trim();
        foreach (var g in games)
        {
            if (f.Length > 0 && g.Title.IndexOf(f, StringComparison.OrdinalIgnoreCase) < 0 &&
                g.Id.IndexOf(f, StringComparison.OrdinalIgnoreCase) < 0) continue;
            var it = new ListViewItem(new[] { g.Title, g.Id, ModEntries(ModDir(g)).Count().ToString() }) { Tag = g };
            list.Items.Add(it);
            if (g == sel) it.Selected = true;
        }
        list.EndUpdate();
        ShowFiles();
    }

    void ShowFiles()
    {
        var g = Selected(false);
        files.BeginUpdate(); files.Items.Clear();
        if (g == null) filesHeader.Text = englishMode ? "Select a game" : "Selecciona un juego";
        else
        {
            string dir = ModDir(g);
            var es = ModEntries(dir).ToList();
            filesHeader.Text = g.Title + ": " + es.Count + (englishMode ? " mods in mods\\" : " mods en mods\\") + Path.GetFileName(dir) +
                               (g.Crc.Length == 8 ? "   (CRC32 ROM " + g.Crc + ")" : "");
            foreach (var x in es.OrderBy(x => Array.IndexOf(TypeDirs, x.Parent.Name)).ThenBy(x => x.Name))
                files.Items.Add(new ListViewItem(new[] { x.Parent.Name, x.Name, ModInfo(x, "idioma"), x.LastWriteTime.ToString("g") }) { Tag = x.FullName });
        }
        files.EndUpdate();
    }

    RomInfo Selected(bool warn = true)
    {
        if (list.SelectedItems.Count == 0) { if (warn) MessageBox.Show("Selecciona un juego."); return null; }
        return (RomInfo)list.SelectedItems[0].Tag;
    }

    string EnsureModDir(RomInfo g)
    {
        string dir = ModDir(g);
        Directory.CreateDirectory(dir);
        string readme = Path.Combine(dir, "LEEME.txt");
        if (!File.Exists(readme))
            File.WriteAllText(readme, "Mods / parches para " + g.Title + "\r\nGame ID: " + g.Id + "\r\nCRC32 de la ROM (.z64): " +
                              g.Crc + "\r\nFuente: romhacking.net\r\n", Encoding.UTF8);
        return dir;
    }

    static void OpenUrl(string url) { Process.Start(new ProcessStartInfo(url) { UseShellExecute = true }); }

    void OpenSearch(object s, EventArgs e)
    {
        var g = Selected(); if (g == null) return;
        lastSearch = g; lastSearchAt = DateTime.Now;
        string cleanName = Regex.Replace(g.Title, @"^\d+\s*-\s*", "").Trim();
        string q = Uri.EscapeDataString(cleanName);
        string targetUrl = urlTemplate.Replace("{q}", q);
        string srcName = "romhacking.net";
        if (sourceMode == 1) {
            targetUrl = "https://" + "gbatemp.net" + "/search/search?keywords=" + q + "+texture+pack&t=post&c[child_nodes]=1&c[nodes][0]=20&c[title_only]=1&o=relevance";
            srcName = "GBAtemp Texturas HD";
        } else if (sourceMode == 2) {
            char first = string.IsNullOrEmpty(cleanName) ? 'A' : char.ToUpperInvariant(cleanName[0]);
            string anchor = (first >= 'A' && first <= 'Z') ? ("#" + first) : "";
            targetUrl = "https://" + "://gametechwiki.com" + "/index.php/List_of_N64_HD_texture_packs" + anchor;
            srcName = "Emulation Wiki Catálogo HD";
        } else if (sourceMode == 3) {
            targetUrl = EvilGamesUrlFor(g);
            srcName = "EvilGames HD";
        }
        OpenUrl(targetUrl);
        SetStatus("Buscando \"" + cleanName + "\" (" + srcName + "). Lo que descargues en 30 min ira a mods\\" + Path.GetFileName(ModDir(g)) + ".");
    }

    void OpenModFolder(object s, EventArgs e)
    {
        var g = Selected(); if (g == null) return;
        OpenUrl(EnsureModDir(g));
    }

    // ---------- Deteccion del juego de un parche ----------

    static readonly HashSet<string> Stop = new HashSet<string> { "the", "of", "and", "a", "s", "64" };

    static string[] Words(string s)
    {
        s = Regex.Replace(s.ToLowerInvariant().Replace("&", " and "), "[^a-z0-9]+", " ");
        return s.Split(new[] { ' ' }, StringSplitOptions.RemoveEmptyEntries);
    }

    // Juego con mas palabras en el nombre (tambien pegadas: "goldeneye007").
    // Exige la mitad de las palabras del titulo y al menos 6 letras coincidentes.
    RomInfo GuessByName(string fileName)
    {
        string compact = string.Concat(Words(Path.GetFileNameWithoutExtension(fileName)));
        RomInfo best = null; double bestScore = 0;
        foreach (var g in games)
        {
            var gw = Words(g.Title).Where(w => !Stop.Contains(w)).Distinct().ToArray();
            if (gw.Length == 0) continue;
            var hits = gw.Where(w => compact.Contains(w)).ToArray();
            double ratio = (double)hits.Length / gw.Length;
            if (ratio < 0.5 || hits.Sum(w => w.Length) < 6) continue;
            double score = hits.Length + ratio;
            if (score > bestScore) { bestScore = score; best = g; }
        }
        return best;
    }

    RomInfo ByCrc(uint crc)
    {
        string h = crc.ToString("X8");
        return games.FirstOrDefault(g => g.Crc == h) ?? games.FirstOrDefault(g => g.RawCrc == h);
    }

    // .bps / .ups: los 12 ultimos bytes son CRC32 origen, destino y parche (little-endian).
    RomInfo ByPatchHeader(byte[] d)
    {
        if (d.Length < 16) return null;
        string magic = Encoding.ASCII.GetString(d, 0, 4);
        if (magic != "BPS1" && magic != "UPS1") return null;
        return ByCrc(BitConverter.ToUInt32(d, d.Length - 12));
    }

    static readonly Regex CrcRe = new Regex(@"CRC(?:-?32)?\s*[:=]?\s*(?:0x)?([0-9A-Fa-f]{8})\b");

    RomInfo ByText(string text)
    {
        foreach (Match m in CrcRe.Matches(text))
        {
            var g = ByCrc(Convert.ToUInt32(m.Groups[1].Value, 16));
            if (g != null) return g;
        }
        return null;
    }

    // "GoldenEye 007 (U) [!].z64" -> "goldeneye 007 (u)": nombre de la ROM sin [etiquetas] ni extension.
    static string NameKey(string fileName)
    {
        string n = Path.GetFileNameWithoutExtension(fileName.Trim());
        n = Regex.Replace(n, @"\[[^\]]*\]", "");
        return Regex.Replace(n, @"\s+", " ").Trim().ToLowerInvariant();
    }

    // ROM cuyo nombre de archivo aparece en el texto (el mas largo si hay varios).
    RomInfo ByRomNameIn(string text)
    {
        string t = Regex.Replace(text.ToLowerInvariant(), @"\s+", " ");
        RomInfo best = null; int bestLen = 0;
        foreach (var g in games)
        {
            string full = Path.GetFileName(g.Path).ToLowerInvariant(), key = NameKey(g.Path);
            int len = t.Contains(full) ? full.Length + 100 : (key.Length >= 8 && t.Contains(key) ? key.Length : 0);
            if (len > bestLen) { bestLen = len; best = g; }
        }
        return best;
    }

    // .xdelta (VCDIFF): la cabecera de aplicacion de xdelta3 guarda "destino//origen/".
    RomInfo ByXdeltaSource(byte[] d)
    {
        if (d.Length < 8 || d[0] != 0xD6 || d[1] != 0xC3 || d[2] != 0xC4) return null;
        int ind = d[4], pos = 5;
        Func<int> varint = () => { int v = 0; while (pos < d.Length) { int b = d[pos++]; v = (v << 7) | (b & 0x7F); if ((b & 0x80) == 0) break; } return v; };
        if ((ind & 1) != 0) pos++;
        if ((ind & 2) != 0) pos += varint();
        if ((ind & 4) == 0) return null;
        int len = varint();
        if (len <= 0 || pos + len > d.Length || len > 4096) return null;
        string app = Encoding.GetEncoding(1252).GetString(d, pos, len);
        var parts = app.Split(new[] { "//" }, StringSplitOptions.None);
        if (parts.Length < 2) return null;
        string src = parts[1].TrimEnd('/');
        src = src.Substring(Math.Max(src.LastIndexOf('/'), src.LastIndexOf('\\')) + 1);
        if (src.Length == 0) return null;
        return games.FirstOrDefault(g => string.Equals(Path.GetFileName(g.Path), src, StringComparison.OrdinalIgnoreCase))
               ?? games.FirstOrDefault(g => NameKey(g.Path) == NameKey(src));
    }

    static readonly string[] TextExts = { ".txt", ".nfo", ".md", ".diz", ".htm", ".html", "" };

    // Devuelve el juego y por que se eligio; null si el contenido no lo identifica.
    RomInfo DetectByContent(string path, out string why)
    {
        why = null;
        if (!indexReady) return null;
        string ext = Path.GetExtension(path).ToLowerInvariant();
        try
        {
            if (ext == ".bps" || ext == ".ups")
            {
                var g = ByPatchHeader(File.ReadAllBytes(path));
                if (g != null) why = "CRC32 de la ROM en el parche";
                return g;
            }
            if (ext == ".xdelta")
            {
                var g = ByXdeltaSource(File.ReadAllBytes(path));
                if (g != null) why = "ROM original en el parche";
                return g;
            }
            if (ext != ".zip") return null;
            using (var z = OpenZip(path))
            {
                // 1) CRC32 de la ROM en parches .bps/.ups (exacto)
                foreach (var e in z.Entries)
                {
                    string ee = Path.GetExtension(e.Name).ToLowerInvariant();
                    if ((ee == ".bps" || ee == ".ups") && e.Length < 64L << 20)
                    {
                        var g = ByPatchHeader(ReadEntry(e));
                        if (g != null) { why = "CRC32 de la ROM en " + e.Name; return g; }
                    }
                }
                var texts = z.Entries.Where(e => e.Name.Length > 0 && e.Length <= 2L << 20 &&
                                                 TextExts.Contains(Path.GetExtension(e.Name).ToLowerInvariant()))
                                     .Select(e => new { e.Name, Text = Encoding.GetEncoding(1252).GetString(ReadEntry(e)) }).ToList();
                // 2) CRC32 de la ROM citado en el LEEME
                foreach (var t in texts)
                {
                    var g = ByText(t.Text);
                    if (g != null) { why = "CRC32 de la ROM en " + t.Name; return g; }
                }
                // 3) nombre de la ROM original guardado en parches .xdelta
                foreach (var e in z.Entries)
                {
                    if (Path.GetExtension(e.Name).ToLowerInvariant() != ".xdelta" || e.Length < 8) continue;
                    var g = ByXdeltaSource(ReadEntry(e, 8192));
                    if (g != null) { why = "ROM original en " + e.Name; return g; }
                }
                // 4) nombre de archivo de la ROM citado en el LEEME
                foreach (var t in texts)
                {
                    var g = ByRomNameIn(t.Text);
                    if (g != null) { why = "nombre de la ROM en " + t.Name; return g; }
                }
            }
        }
        catch { }
        return null;
    }

    // Los zip sin la marca UTF-8 usan la pagina de codigos de DOS (437): "leme" -> "leeme" con tilde.
    static ZipArchive OpenZip(string path) { return ZipFile.Open(path, ZipArchiveMode.Read, Encoding.GetEncoding(437)); }

    static byte[] ReadEntry(ZipArchiveEntry e, int max = int.MaxValue)
    {
        var ms = new MemoryStream();
        using (var st = e.Open())
        {
            var buf = new byte[65536]; int n;
            while (ms.Length < max && (n = st.Read(buf, 0, (int)Math.Min(buf.Length, max - ms.Length))) > 0) ms.Write(buf, 0, n);
        }
        return ms.ToArray();
    }

    RomInfo RecentSearch() { return lastSearch != null && DateTime.Now - lastSearchAt < TimeSpan.FromMinutes(30) ? lastSearch : null; }

    // ---------- Mover y descomprimir ----------

    // Instala en mods/<GAMEID>/<Tipo>/<mod>/: mueve el archivo, descomprime .zip/.7z/.rar (y los
    // borra si la extraccion acaba bien), quita lo de otras plataformas, clasifica y escribe mod.txt.
    string Install(string path, RomInfo game)
    {
        string dir = EnsureModDir(game);
        string name = Path.GetFileName(path);
        string stage = Unique(Path.Combine(dir, "_instalando"));
        Directory.CreateDirectory(stage);
        string note = "";
        if (IsArchive(path))
        {
            string arc = Path.Combine(dir, "_instalando_" + Guid.NewGuid().ToString("N") + Path.GetExtension(path));
            File.Move(path, arc);
            string err = Extract(arc, stage);
            if (err == null)
            {
                File.Delete(arc);
                var removed = PruneForeign(stage);
                if (removed.Count > 0) note = " (descartado de otras plataformas: " + string.Join(", ", removed) + ")";
            }
            else
            {
                foreach (var e in Directory.GetFileSystemEntries(stage))
                    if (Directory.Exists(e)) Directory.Delete(e, true); else File.Delete(e);
                File.Move(arc, Path.Combine(stage, name));
                note = " (NO se pudo descomprimir: " + err + "; se conserva el comprimido)";
            }
        }
        else File.Move(path, Path.Combine(stage, name));

        var kind = Classify(stage, name);
        string target = PlaceMod(stage, dir, kind, Path.GetFileNameWithoutExtension(name));
        var rom = RomFromPatches(target);   // ROM exacta si varias comparten Game ID
        WriteModInfo(target, kind, rom != null && string.Equals(ModDir(rom), dir, StringComparison.OrdinalIgnoreCase) ? rom : game, name);
        return name + " -> mods\\" + Path.GetFileName(dir) + "\\" + kind.Type + "\\" + Path.GetFileName(target) +
               (kind.Lang != null ? "  [" + kind.Lang + "]" : "") + note;
    }

    static string PlaceMod(string src, string gameDir, ModKind kind, string modName)
    {
        string typeDir = Path.Combine(gameDir, kind.Type);
        Directory.CreateDirectory(typeDir);
        string target = Unique(Path.Combine(typeDir, SafeDir(modName)));
        Directory.Move(src, target);
        return target;
    }

    void WriteModInfo(string modDir, ModKind kind, RomInfo game, string origin)
    {
        var sb = new StringBuilder();
        sb.Append("tipo=").Append(kind.Type).Append("\r\n");
        sb.Append("idioma=").Append(kind.Lang ?? "").Append("\r\n");
        sb.Append("juego=").Append(game.Title).Append("\r\n");
        sb.Append("gameid=").Append(game.Id).Append("\r\n");
        sb.Append("crc32_rom=").Append(game.Crc).Append("\r\n");
        sb.Append("origen=").Append(origin).Append("\r\n");
        sb.Append("instalado=").Append(DateTime.Now.ToString("s")).Append("\r\n");
        sb.Append("parches=").Append(string.Join(";", Directory.GetFiles(modDir, "*", SearchOption.AllDirectories)
            .Where(f => PatchExts.Contains(Path.GetExtension(f).ToLowerInvariant()))
            .Select(f => f.Substring(modDir.Length + 1)))).Append("\r\n");
        File.WriteAllText(Path.Combine(modDir, "mod.txt"), sb.ToString(), new UTF8Encoding(false));
    }

    // ---------- Tipo de mod ----------

    // Carpetas de tipo dentro de mods/<GAMEID>/ (nombres fijos, sin acentos, para N64RecompStudio).
    public static readonly string[] TypeDirs = { "Traducciones", "Hacks", "Texturas", "Partidas", "Trucos", "Utilidades", "Documentos", "Otros" };
    static readonly string[] PatchExts = { ".ips", ".bps", ".ups", ".xdelta", ".aps", ".ppf" };
    static readonly string[] SaveExts = { ".eep", ".sra", ".fla", ".mpk", ".srm" };
    static readonly string[] ImageExts = { ".png", ".bmp", ".dds" };
    static readonly string[] DocExts = { ".txt", ".nfo", ".md", ".diz", ".pdf", ".doc", ".docx", ".rtf", ".htm", ".html" };

    // Idioma: palabras largas (se buscan dentro del nombre pegado) y abreviaturas (palabra suelta).
    static readonly string[][] Langs = {
        new[] { "Espanol", "spanish|espanol|castellano|traduccion", "esp|spa" },
        new[] { "Ingles", "english", "eng" },
        new[] { "Frances", "french|francais|traduction", "fr|fra|fre" },
        new[] { "Aleman", "german|deutsch|ubersetzung", "ger|deu" },
        new[] { "Italiano", "italian|traduzione", "ita" },
        new[] { "Portugues", "portuguese|portugues|brazil|brasil|traducao", "por|ptbr|pt" },
        new[] { "Ruso", "russian", "rus" },
        new[] { "Polaco", "polish|polski", "pol" },
        new[] { "Neerlandes", "dutch|nederlands", "nl" },
        new[] { "Catalan", "catalan|catala", "cat" },
        new[] { "Gallego", "galician|galego", "gal" },
        new[] { "Sueco", "swedish|svenska", "swe" },
        new[] { "Turco", "turkish|turkce", "tur" },
        new[] { "Griego", "greek", "gre" },
        new[] { "Chino", "chinese", "chn|chi" },
        new[] { "Coreano", "korean", "kor" },
    };

    // Minusculas, sin acentos (espanol, traduccion...).
    static string Plain(string s)
    {
        var d = s.ToLowerInvariant().Normalize(NormalizationForm.FormD);
        var sb = new StringBuilder(d.Length);
        foreach (var c in d)
            if (System.Globalization.CharUnicodeInfo.GetUnicodeCategory(c) != System.Globalization.UnicodeCategory.NonSpacingMark) sb.Append(c);
        return sb.ToString();
    }

    static string LangFromNames(string names)
    {
        var tokens = new HashSet<string>(Words(names));
        string compact = string.Concat(Words(names));
        foreach (var l in Langs)
            if (l[1].Split('|').Any(k => compact.Contains(k)) || l[2].Split('|').Any(tokens.Contains)) return l[0];
        return null;
    }

    static string LangFromText(string text)
    {
        string best = null; int bestN = 0;
        foreach (var l in Langs)
        {
            int n = l[1].Split('|').Sum(k => Regex.Matches(text, @"\b" + k).Count);
            if (n > bestN) { bestN = n; best = l[0]; }
        }
        return best;
    }

    public class ModKind { public string Type, Lang; }

    static ModKind Classify(string modDir, string originalName)
    {
        var all = Directory.GetFiles(modDir, "*", SearchOption.AllDirectories)
            .Where(f => !Path.GetFileName(f).Equals("mod.txt", StringComparison.OrdinalIgnoreCase)).ToList();
        Func<string[], int> count = exts => all.Count(f => exts.Contains(Path.GetExtension(f).ToLowerInvariant()));
        int patches = count(PatchExts), images = count(ImageExts), saves = count(SaveExts);
        int texPacks = count(new[] { ".htc", ".hts" }), cheats = count(new[] { ".cht" }), exes = count(new[] { ".exe", ".dll", ".jar", ".bat" });
        int docs = count(DocExts);

        string names = Plain(originalName + " " + string.Join(" ", all.Select(f => f.Substring(modDir.Length))));
        string readme = Plain(string.Join("\n", all.Where(f => DocExts.Contains(Path.GetExtension(f).ToLowerInvariant()) &&
                                                               Path.GetExtension(f).ToLowerInvariant() != ".pdf" &&
                                                               new FileInfo(f).Length < 512 * 1024)
                                                   .Select(f => Encoding.GetEncoding(1252).GetString(File.ReadAllBytes(f)))));
        var k = new ModKind();
        if (patches > 0)
        {
            string lang = LangFromNames(names);
            bool trans = lang != null || Regex.IsMatch(names, "translat|traduc") ||
                         Regex.IsMatch(readme, @"traduccion|traducao|traduction|traduzione|ubersetzung|translation patch|fan translation|translated (in)?to|translation of");
            if (trans) { k.Type = "Traducciones"; k.Lang = lang ?? LangFromText(readme); }
            else k.Type = "Hacks";
        }
        else if (texPacks > 0 || images >= 20 || Regex.IsMatch(names, "texture|textura|hires|hi-res|hd pack")) k.Type = "Texturas";
        else if (saves > 0) k.Type = "Partidas";
        else if (cheats > 0 || Regex.IsMatch(names, "gameshark|cheat|truco")) k.Type = "Trucos";
        else if (exes > 0) k.Type = "Utilidades";
        else if (docs > 0 && docs == all.Count) k.Type = "Documentos";
        else k.Type = "Otros";
        return k;
    }

    RomInfo RomFromPatches(string modDir)
    {
        foreach (var f in Directory.GetFiles(modDir, "*", SearchOption.AllDirectories))
        {
            string ext = Path.GetExtension(f).ToLowerInvariant();
            if (ext != ".bps" && ext != ".ups" && ext != ".xdelta") continue;
            try
            {
                byte[] d;
                using (var fs = File.OpenRead(f))
                {
                    if (ext == ".xdelta") { d = new byte[Math.Min(8192, fs.Length)]; fs.Read(d, 0, d.Length); }
                    else { d = new byte[fs.Length]; fs.Read(d, 0, d.Length); }
                }
                var g = ext == ".xdelta" ? ByXdeltaSource(d) : ByPatchHeader(d);
                if (g != null) return g;
            }
            catch { }
        }
        return null;
    }

    // Lo que haya en mods/<GAMEID>/ fuera de las carpetas de tipo (versiones anteriores) se clasifica y se mueve.
    void OrganizeExisting()
    {
        foreach (var g in games.GroupBy(x => ModDir(x), StringComparer.OrdinalIgnoreCase).Select(x => x.First()))
        {
            string dir = ModDir(g);
            if (!Directory.Exists(dir)) continue;
            foreach (var e in Directory.GetFileSystemEntries(dir))
            {
                string n = Path.GetFileName(e);
                if (n == "LEEME.txt" || n.StartsWith("_instalando") || TypeDirs.Contains(n, StringComparer.OrdinalIgnoreCase)) continue;
                try
                {
                    string modDir = e, modName = n;
                    if (File.Exists(e))
                    {
                        if (!IsMod(e)) continue;
                        modName = Path.GetFileNameWithoutExtension(n);
                        modDir = Unique(Path.Combine(dir, "_instalando"));
                        Directory.CreateDirectory(modDir);
                        File.Move(e, Path.Combine(modDir, n));
                    }
                    var kind = Classify(modDir, n);
                    string target = PlaceMod(modDir, dir, kind, modName);
                    // Si varias ROMs comparten Game ID, la exacta sale del propio parche (CRC32 o nombre en .xdelta).
                    var rom = RomFromPatches(target);
                    if (rom == null || !string.Equals(ModDir(rom), dir, StringComparison.OrdinalIgnoreCase)) rom = g;
                    if (!File.Exists(Path.Combine(target, "mod.txt"))) WriteModInfo(target, kind, rom, n);
                }
                catch { /* se deja como estaba */ }
            }
        }
    }

    // Versiones para otras consolas o emuladores de otra plataforma (p. ej. "Wii Emulator Compatible
    // Old Version"): se borran tras descomprimir. Se compara por palabras sueltas del nombre.
    static readonly Regex ForeignRe = new Regex(
        @"(^|[^a-z0-9])(wii|wiiu|wii u|virtual console|vc|gamecube|gcn|ngc|dolphin|switch|nso|3ds|nds|ds|psp|vita|" +
        @"ps1|ps2|ps3|ps4|ps5|psx|playstation|xbox|dreamcast|saturn|snes|nes|gba|gbc|genesis|megadrive|mega drive)(?=$|[^a-z0-9])",
        RegexOptions.IgnoreCase);

    static List<string> PruneForeign(string root)
    {
        var removed = new List<string>();
        foreach (var d in Directory.GetDirectories(root, "*", SearchOption.AllDirectories).OrderBy(x => x.Length))
        {
            if (!Directory.Exists(d) || !ForeignRe.IsMatch(Path.GetFileName(d))) continue;
            try { Directory.Delete(d, true); removed.Add(Path.GetFileName(d) + "\\"); } catch { }
        }
        foreach (var f in Directory.GetFiles(root, "*", SearchOption.AllDirectories))
        {
            if (!ForeignRe.IsMatch(Path.GetFileNameWithoutExtension(f))) continue;
            try { File.Delete(f); removed.Add(Path.GetFileName(f)); } catch { }
        }
        return removed;
    }

    static string Extract(string archive, string outDir)
    {
        try
        {
            Directory.CreateDirectory(outDir);
            string root = Path.GetFullPath(outDir).TrimEnd('\\') + "\\";
            if (Path.GetExtension(archive).ToLowerInvariant() == ".zip")
            {
                using (var z = OpenZip(archive))
                {
                    // Algunos zip guardan carpetas sin "/" final: es carpeta toda entrada que contiene a otras.
                    var parents = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
                    foreach (var e in z.Entries)
                    {
                        string n = e.FullName.Replace('\\', '/').TrimEnd('/');
                        for (int i = n.LastIndexOf('/'); i > 0; i = n.LastIndexOf('/', i - 1)) parents.Add(n.Substring(0, i));
                    }
                    foreach (var e in z.Entries)
                    {
                        string name = e.FullName.Replace('\\', '/');
                        string full = Path.GetFullPath(Path.Combine(outDir, name.TrimEnd('/')));
                        if (!full.StartsWith(root, StringComparison.OrdinalIgnoreCase)) continue;   // rutas que salen de la carpeta
                        if (name.EndsWith("/") || parents.Contains(name)) { Directory.CreateDirectory(full); continue; }
                        Directory.CreateDirectory(Path.GetDirectoryName(full));
                        e.ExtractToFile(full, false);
                    }
                }
                return null;
            }
            // .7z / .rar: tar.exe de Windows (libarchive); rechaza rutas absolutas y "..".
            string tar = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.System), "tar.exe");
            if (!File.Exists(tar)) return "no se encontro tar.exe de Windows";
            var psi = new ProcessStartInfo(tar, "-xf \"" + archive + "\" -C \"" + outDir + "\"")
            { UseShellExecute = false, CreateNoWindow = true, RedirectStandardError = true };
            using (var p = Process.Start(psi))
            {
                string se = p.StandardError.ReadToEnd();
                if (!p.WaitForExit(300000)) { try { p.Kill(); } catch { } return "tiempo agotado"; }
                if (p.ExitCode != 0) return se.Trim().Length > 0 ? se.Trim() : "tar devolvio " + p.ExitCode;
            }
            return Directory.EnumerateFileSystemEntries(outDir).Any() ? null : "el archivo estaba vacio";
        }
        catch (Exception ex) { return ex.Message; }
    }

    void ScanDownloads(object s, EventArgs e)
    {
        if (!Directory.Exists(downloadsDir)) { MessageBox.Show("No existe la carpeta de descargas:\n" + downloadsDir); return; }
        var found = new DirectoryInfo(downloadsDir).GetFiles().Where(f => IsMod(f.Name))
            .OrderByDescending(f => f.LastWriteTime).ToList();
        if (found.Count == 0) { MessageBox.Show("No hay parches (.zip/.7z/.ips/.bps/.xdelta...) en:\n" + downloadsDir); return; }
        if (!indexReady) MessageBox.Show("Aun se estan leyendo las ROMs: la deteccion por CRC32 no estara disponible hasta que termine.");

        var recent = RecentSearch(); var sel = Selected(false);
        var byLabel = new Dictionary<string, RomInfo>();
        var choices = new List<string> { NoGame };
        foreach (var g in games) if (!byLabel.ContainsKey(g.Label)) { byLabel[g.Label] = g; choices.Add(g.Label); }

        using (var dlg = new Form { Text = "Mods encontrados en " + downloadsDir, Width = 1000, Height = 480, StartPosition = FormStartPosition.CenterParent })
        {
            var grid = new DataGridView { Dock = DockStyle.Fill, AllowUserToAddRows = false, AllowUserToDeleteRows = false,
                                          RowHeadersVisible = false, AutoSizeColumnsMode = DataGridViewAutoSizeColumnsMode.Fill };
            grid.Columns.Add(new DataGridViewTextBoxColumn { HeaderText = "Archivo", ReadOnly = true, FillWeight = 35 });
            grid.Columns.Add(new DataGridViewTextBoxColumn { HeaderText = "Detectado por", ReadOnly = true, FillWeight = 25 });
            var col = new DataGridViewComboBoxColumn { HeaderText = "Mover a mods\\ de...", FillWeight = 40, FlatStyle = FlatStyle.Flat };
            col.Items.AddRange(choices.ToArray());
            grid.Columns.Add(col);
            foreach (var f in found)
            {
                string why; var g = DetectByContent(f.FullName, out why);
                if (g == null) { g = GuessByName(f.Name); if (g != null) why = "nombre del archivo"; }
                if (g == null && recent != null && DateTime.Now - f.LastWriteTime < TimeSpan.FromHours(2)) { g = recent; why = "ultimo juego buscado"; }
                grid.Rows.Add(f.Name, why ?? "-", g == null ? NoGame : g.Label);
            }
            var bottom = new FlowLayoutPanel { Dock = DockStyle.Bottom, Height = 40, FlowDirection = FlowDirection.RightToLeft, Padding = new Padding(4) };
            var ok = new Button { Text = "Mover y descomprimir", AutoSize = true, DialogResult = DialogResult.OK };
            var cancel = new Button { Text = "Cancelar", AutoSize = true, DialogResult = DialogResult.Cancel };
            bottom.Controls.Add(ok); bottom.Controls.Add(cancel);
            if (sel != null)
                bottom.Controls.Add(Btn("Todos a \"" + sel.Title + "\"", (a, b) => { foreach (DataGridViewRow r in grid.Rows) r.Cells[2].Value = sel.Label; }));
            bottom.Controls.Add(new Label { Text = "\"" + NoGame + "\" lo deja en Descargas. Se descomprimen, se borran los comprimidos y se ordenan por tipo.", AutoSize = true, Padding = new Padding(0, 8, 20, 0) });
            dlg.Controls.Add(grid); dlg.Controls.Add(bottom); dlg.AcceptButton = ok; dlg.CancelButton = cancel;
            if (dlg.ShowDialog(this) != DialogResult.OK) return;
            grid.EndEdit();

            var report = new StringBuilder(); int moved = 0;
            Cursor = Cursors.WaitCursor;
            for (int i = 0; i < found.Count; i++)
            {
                string label = grid.Rows[i].Cells[2].Value as string; RomInfo g;
                if (label == null || !byLabel.TryGetValue(label, out g)) continue;
                try { report.AppendLine(Install(found[i].FullName, g)); moved++; }
                catch (Exception ex) { report.AppendLine(found[i].Name + ": ERROR " + ex.Message); }
            }
            Cursor = Cursors.Default;
            SetStatus(moved + " archivo(s) instalados en mods\\.");
            if (report.Length > 0) MessageBox.Show(report.ToString(), "Resultado");
        }
        Fill();
    }

    // ---------- Descargas nuevas mientras el programa esta abierto ----------

    void StartWatcher()
    {
        if (!Directory.Exists(downloadsDir)) return;
        watcher = new FileSystemWatcher(downloadsDir) { IncludeSubdirectories = false };
        watcher.Created += (s, e) => OnDownload(e.FullPath);
        watcher.Renamed += (s, e) => OnDownload(e.FullPath);   // .crdownload / .part -> nombre final
        watcher.EnableRaisingEvents = true;
    }

    void OnDownload(string path)
    {
        if (!IsMod(path)) return;
        ThreadPool.QueueUserWorkItem(_ =>
        {
            for (int i = 0; i < 60; i++)   // espera a que el navegador suelte el archivo
            {
                Thread.Sleep(1000);
                try
                {
                    if (!File.Exists(path)) return;
                    using (File.Open(path, FileMode.Open, FileAccess.Read, FileShare.None)) { }
                }
                catch (IOException) { continue; }
                catch (UnauthorizedAccessException) { continue; }

                // El CRC32 identifica el juego con certeza; el nombre o la ultima busqueda
                // solo se usan si se acaba de buscar un juego desde el programa.
                string why; var game = DetectByContent(path, out why);
                if (game == null && RecentSearch() != null) game = GuessByName(Path.GetFileName(path)) ?? RecentSearch();
                if (game == null)
                {
                    BeginInvoke((Action)(() => SetStatus("Nuevo archivo en Descargas: " + Path.GetFileName(path) +
                                                        " (usa \"Buscar mods en Descargas\" para asignarlo)")));
                    return;
                }
                string msg;
                try { msg = Install(path, game); } catch (Exception ex) { msg = Path.GetFileName(path) + ": ERROR " + ex.Message; }
                BeginInvoke((Action)(() => { SetStatus(msg); Fill(); }));
                return;
            }
        });
    }
}
