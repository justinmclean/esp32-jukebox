// Jukebox: a simple app launcher for the M5Stack CoreS3 / CoreS3 SE.
//
// On power-on or reset the bootloader hook erases otadata, so this
// launcher (factory partition) runs. If an app has been run before it
// counts down and boots it; tap the screen to stay here instead.
//
// The list shows installed apps (one per ota_N slot) at the top: tap to
// run, long-press to remove. Below them are the SD card's folders, then any
// app images in its top folder. Tap a folder to list its apps, and "Back" to
// return. Tap an app image to install it into a slot and run it. A card file
// with the same name as an installed app is listed only if it is a different
// build, marked "update": tapping it replaces the installed copy. A folder
// with an update in it is marked "update" too.

#include <M5Unified.h>
#include <SD.h>
#include <SPI.h>
#include <Preferences.h>
#include <esp_ota_ops.h>
#include <esp_app_format.h>
#include <vector>
#include <algorithm>

static constexpr int SD_SCK = 36, SD_MISO = 35, SD_MOSI = 37, SD_CS = 4;
static constexpr uint32_t COUNTDOWN_MS = 2000;
static constexpr uint32_t HOLD_MS = 700;
static int SCR_W = 320, SCR_H = 240;  // set from the display in setup()
static constexpr int HEADER_H = 28, ROW_H = 28;
static constexpr int LIST_TOP = HEADER_H;
static int LIST_HEIGHT = 240 - HEADER_H;

static constexpr uint32_t C_BG = 0x000000, C_FG = 0x00FF66, C_DIM = 0x007A33, C_HI = 0x003318, C_ERR = 0xFF4040,
                          C_APP = 0xFFFFFF;

struct Slot {
    const esp_partition_t *part;
    String name;       // empty if the slot is free
    uint32_t lastUse;  // higher is more recent
    uint8_t sha[32];   // the app's build: the SHA-256 of its ELF, from its esp_app_desc_t
    bool hasSha;
};

struct Entry {
    String label;  // what is shown
    String path;   // SD path for files
    int slot;      // slot index for installed apps, -1 for files
    uint8_t sha[32] = {};  // a file's build, as Slot::sha
    bool hasSha = false;
    bool update = false;   // a different build of an installed app
    bool dir = false;      // a folder on the card: label is its path
    bool back = false;     // the "Back" row at the top of a folder
    int files = 0;         // for a folder: how many apps it holds
};

static std::vector<Slot> slots;
static std::vector<Entry> entries;  // installed apps, then every app file on the card
static std::vector<Entry> view;     // the rows on screen: the top level, or one folder
static String folder;               // the open folder, "" at the top level
static M5Canvas list(&M5.Display);
static Preferences prefs;
static bool sdOk = false;
static int scrollY = 0;

// ---------- slots ----------

static String key(const char *prefix, int i) { return String(prefix) + i; }

static bool slotHasApp(const Slot &s) {
    esp_app_desc_t desc;
    return esp_ota_get_partition_description(s.part, &desc) == ESP_OK;
}

static void loadSlots() {
    slots.clear();
    for (int sub = ESP_PARTITION_SUBTYPE_APP_OTA_MIN; sub < ESP_PARTITION_SUBTYPE_APP_OTA_MAX; sub++) {
        const esp_partition_t *p = esp_partition_find_first(ESP_PARTITION_TYPE_APP, (esp_partition_subtype_t)sub, nullptr);
        if (!p) break;
        slots.push_back({p, "", 0});
    }
    for (size_t i = 0; i < slots.size(); i++) {
        Slot &s = slots[i];
        if (!slotHasApp(s)) {
            if (prefs.isKey(key("n", i).c_str())) prefs.remove(key("n", i).c_str());
            continue;
        }
        if (prefs.getInt("inst", -1) == (int)i) {
            // Marked while an install was writing it, and never finished:
            // wipe it so a half-written app is never run.
            esp_partition_erase_range(s.part, 0, 0x1000);
            prefs.remove(key("n", i).c_str());
            prefs.remove(key("u", i).c_str());
            continue;
        }
        // An app with no saved name keeps its slot. Apps share NVS with
        // Jukebox, so one that clears it would otherwise lose every slot.
        s.name = prefs.getString(key("n", i).c_str(), "");
        if (s.name.isEmpty()) s.name = "slot " + String(i + 1);
        s.lastUse = prefs.getUInt(key("u", i).c_str(), 0);
        esp_app_desc_t desc;
        s.hasSha = esp_ota_get_partition_description(s.part, &desc) == ESP_OK;
        if (s.hasSha) memcpy(s.sha, desc.app_elf_sha256, sizeof s.sha);
    }
    prefs.remove("inst");
}

static void touchSlot(int i) {
    uint32_t seq = prefs.getUInt("seq", 0) + 1;
    prefs.putUInt("seq", seq);
    prefs.putUInt(key("u", i).c_str(), seq);
    prefs.putInt("last", i);
    slots[i].lastUse = seq;
}

static void runSlot(int i) {
    if (i < 0 || i >= (int)slots.size() || !slotHasApp(slots[i])) return;
    esp_err_t err = esp_ota_set_boot_partition(slots[i].part);
    Serial.printf("run: slot %d %s: %s\n", i, slots[i].name.c_str(), esp_err_to_name(err));
    if (err != ESP_OK) return;
    touchSlot(i);
    M5.Display.fillScreen(C_BG);
    SD.end();
    delay(50);
    esp_restart();  // software reset: the bootloader hook leaves otadata alone
}

static void removeSlot(int i) {
    esp_partition_erase_range(slots[i].part, 0, 0x1000);  // breaks the image header
    prefs.remove(key("n", i).c_str());
    prefs.remove(key("u", i).c_str());
    if (prefs.getInt("last", -1) == i) prefs.remove("last");
    slots[i].name = "";
    slots[i].lastUse = 0;
}

// Where an app of this name and size goes: the slot it is already in, else
// the smallest free slot that fits, else the least recently used that fits.
static int pickSlot(const String &name, size_t size) {
    for (size_t i = 0; i < slots.size(); i++)
        if (slots[i].name == name && slots[i].part->size >= size) return i;
    int best = -1;
    for (size_t i = 0; i < slots.size(); i++)
        if (slots[i].name.isEmpty() && slots[i].part->size >= size &&
            (best < 0 || slots[i].part->size < slots[best].part->size))
            best = i;
    if (best >= 0) return best;
    for (size_t i = 0; i < slots.size(); i++)
        if (slots[i].part->size >= size && (best < 0 || slots[i].lastUse < slots[best].lastUse)) best = i;
    return best;
}

// ---------- drawing helpers ----------

// A vinyl record: black disc, grooves, a green label and the spindle hole.
template <typename G> static void record(G &g, int x, int y, int r) {
    g.fillCircle(x, y, r, (uint32_t)0x101010);
    for (int k = r - 2; k > r / 2; k -= 2) g.drawCircle(x, y, k, (uint32_t)0x2A2A2A);
    g.fillCircle(x, y, r / 3 + 1, C_FG);
    g.fillCircle(x, y, 1, C_BG);
}

// Title with a record beside it, and one light per slot: lit when it holds an app.
static void header(const char *text) {
    M5.Display.fillRect(0, 0, SCR_W, HEADER_H, C_BG);
    record(M5.Display, 15, HEADER_H / 2, 10);
    M5.Display.setTextColor(C_FG, C_BG);
    M5.Display.setTextDatum(middle_left);
    M5.Display.setFont(&fonts::FreeMonoBold9pt7b);
    M5.Display.drawString(text, 32, HEADER_H / 2);
    for (size_t i = 0; i < slots.size(); i++) {
        int x = SCR_W - 10 - (int)(slots.size() - 1 - i) * 12, y = HEADER_H / 2;
        if (slots[i].name.isEmpty()) M5.Display.drawCircle(x, y, 4, C_DIM);
        else {
            M5.Display.fillCircle(x, y, 5, C_HI);       // a soft halo, then the light
            M5.Display.fillCircle(x, y, 3, C_FG);
        }
    }
    M5.Display.drawFastHLine(0, HEADER_H - 1, SCR_W, C_DIM);
}

static void message(const char *line1, const char *line2 = nullptr, uint32_t colour = C_FG) {
    M5.Display.fillRect(0, LIST_TOP, SCR_W, LIST_HEIGHT, C_BG);
    M5.Display.setTextColor(colour, C_BG);
    M5.Display.setTextDatum(middle_center);
    M5.Display.setFont(&fonts::FreeMono9pt7b);
    M5.Display.drawString(line1, SCR_W / 2, LIST_TOP + LIST_HEIGHT / 2 - (line2 ? 12 : 0));
    if (line2) M5.Display.drawString(line2, SCR_W / 2, LIST_TOP + LIST_HEIGHT / 2 + 12);
}

// Trims the front of s until it fits width in g's current font.
template <typename G> static String fitIn(G &g, const String &s, int width) {
    String n = s;
    while (g.textWidth(n) > width && n.length() > 4) n.remove(0, 1);
    return n;
}
static String fit(const String &s, int width) { return fitIn(M5.Display, s, width); }

// ---------- SD scan ----------

// True if the file is an ESP32 app image, either plain (magic 0xE9 at 0)
// or merged (partition table at 0x8000, app at 0x10000). Filters out model
// weights and other data files that happen to end in .bin.
static bool isAppImage(File &f) {
    uint8_t b = 0;
    if (f.read(&b, 1) != 1 || b != 0xE9) return false;
    if (f.size() <= 0x10000) return true;
    uint8_t magic[2] = {0, 0};
    f.seek(0x8000);
    if (f.read(magic, 2) != 2 || magic[0] != 0xAA || magic[1] != 0x50) return true;  // plain app
    f.seek(0x10000);
    return f.read(&b, 1) == 1 && b == 0xE9;  // merged image
}

static void scanDir(const String &dirPath, int depth) {
    File dir = SD.open(dirPath);
    if (!dir || !dir.isDirectory()) return;
    std::vector<String> subdirs;
    for (File f = dir.openNextFile(); f; f = dir.openNextFile()) {
        String name = f.name();
        String full = dirPath.endsWith("/") ? dirPath + name : dirPath + "/" + name;
        String lower = name;
        lower.toLowerCase();
        if (name.startsWith(".")) {
            // hidden: skip
        } else if (f.isDirectory()) {
            if (depth > 0 && lower != "models") subdirs.push_back(full);
        } else if (lower.endsWith(".bin") && isAppImage(f)) {
            String label = full.substring(1, full.length() - 4);  // drop leading "/" and ".bin"
            Entry e{label, full, -1};
            // The app's esp_app_desc_t follows the image and segment headers, at the
            // app's start: 0 in a plain image, 0x10000 in a merged one.
            size_t start = 0;
            uint8_t magic[2] = {0, 0};
            if (f.size() > 0x10000 && f.seek(0x8000) && f.read(magic, 2) == 2 && magic[0] == 0xAA && magic[1] == 0x50)
                start = 0x10000;
            esp_app_desc_t desc;
            if (f.seek(start + sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t)) &&
                f.read((uint8_t *)&desc, sizeof desc) == sizeof desc && desc.magic_word == ESP_APP_DESC_MAGIC_WORD) {
                memcpy(e.sha, desc.app_elf_sha256, sizeof e.sha);
                e.hasSha = true;
            }
            entries.push_back(e);
        }
        f.close();
    }
    dir.close();
    for (auto &d : subdirs) scanDir(d, depth - 1);  // after closing, to keep few files open
}

// The top level: installed apps, the card's top folders (each with how many apps it holds),
// then the app files in the top folder. In a folder: "Back", then its app files.
static void buildView() {
    view.clear();
    if (folder.isEmpty()) {
        std::vector<Entry> dirs, files;
        for (auto &e : entries) {
            if (e.slot >= 0) { view.push_back(e); continue; }
            int cut = e.label.indexOf('/');
            if (cut < 0) { files.push_back(e); continue; }
            String d = e.label.substring(0, cut);
            auto it = std::find_if(dirs.begin(), dirs.end(), [&](const Entry &x) { return x.label == d; });
            if (it == dirs.end()) { Entry x{d, "", -1}; x.dir = true; dirs.push_back(x); it = dirs.end() - 1; }
            it->files++;
            it->update |= e.update;
        }
        view.insert(view.end(), dirs.begin(), dirs.end());
        view.insert(view.end(), files.begin(), files.end());
    } else {
        Entry b{"Back", "", -1};
        b.back = true;
        view.push_back(b);
        for (auto &e : entries)
            if (e.slot < 0 && e.label.startsWith(folder + "/")) view.push_back(e);
    }
    scrollY = 0;
}

static void title() { header(folder.isEmpty() ? "JUKEBOX" : ("JUKEBOX/" + folder).c_str()); }

static void buildList() {
    entries.clear();
    if (sdOk) scanDir("/", 2);
    // Hide SD files that are already installed in a slot: the same name and the same
    // build. A different build of an installed app stays, marked as an update.
    entries.erase(std::remove_if(entries.begin(), entries.end(), [](Entry &e) {
        String name = e.label.substring(e.label.lastIndexOf('/') + 1);
        for (auto &s : slots) {
            if (s.name != name) continue;
            if (!e.hasSha || !s.hasSha || !memcmp(e.sha, s.sha, sizeof e.sha)) return true;
            e.update = true;
        }
        return false;
    }), entries.end());
    std::sort(entries.begin(), entries.end(), [](const Entry &a, const Entry &b) {
        return a.label.compareTo(b.label) < 0;
    });
    // Installed apps first, in slot order.
    std::vector<int> order;
    for (size_t i = 0; i < slots.size(); i++)
        if (!slots[i].name.isEmpty()) order.push_back(i);
    std::vector<Entry> apps;
    for (int i : order) apps.push_back({slots[i].name, "", i});
    entries.insert(entries.begin(), apps.begin(), apps.end());
    buildView();
}

// ---------- list drawing ----------

static int maxScroll() {
    int total = view.size() * ROW_H;
    return total > LIST_HEIGHT ? total - LIST_HEIGHT : 0;
}

static void drawList(int highlight = -1) {
    list.fillSprite(C_BG);
    list.setFont(&fonts::FreeMono9pt7b);
    list.setTextDatum(middle_left);
    for (size_t i = 0; i < view.size(); i++) {
        int y = i * ROW_H - scrollY;
        if (y + ROW_H < 0 || y > LIST_HEIGHT) continue;
        const Entry &e = view[i];
        int cy = y + ROW_H / 2;
        bool hi = (int)i == highlight;
        if (e.back || e.dir) {
            // A folder, or the way back out of one: a folder shape, then its name.
            if (hi) {
                list.fillRoundRect(3, y + 2, SCR_W - 12, ROW_H - 4, 6, C_HI);
                list.drawRoundRect(3, y + 2, SCR_W - 12, ROW_H - 4, 6, C_FG);
            }
            if (e.back) {
                list.fillTriangle(11, cy, 21, cy - 6, 21, cy + 6, C_FG);
            } else {
                list.fillRoundRect(9, cy - 5, 17, 12, 2, C_FG);
                list.fillRoundRect(9, cy - 8, 8, 5, 1, C_FG);
            }
            list.setTextDatum(middle_left);
            list.setTextColor(C_FG);
            String right = e.dir ? (e.update ? String("update") : String(e.files)) : String("");
            int tag = 0;
            if (right.length()) {
                list.setTextDatum(middle_right);
                list.setTextColor(e.update ? C_APP : C_DIM);
                list.drawString(right, SCR_W - 12, cy);
                tag = list.textWidth(right) + 8;
                list.setTextDatum(middle_left);
                list.setTextColor(C_FG);
            }
            list.drawString(fitIn(list, e.dir ? e.label + "/" : e.label, SCR_W - 52 - tag), 34, cy);
        } else if (e.slot >= 0) {
            // An installed app: a card with its slot number, like a jukebox selection.
            if (hi) list.fillRoundRect(3, y + 2, SCR_W - 12, ROW_H - 4, 6, C_HI);
            list.drawRoundRect(3, y + 2, SCR_W - 12, ROW_H - 4, 6, hi ? C_FG : C_HI);
            list.fillCircle(17, cy, 9, C_FG);
            list.setFont(&fonts::Font2);
            list.setTextDatum(middle_center);
            list.setTextColor(C_BG);
            list.drawNumber(e.slot + 1, 17, cy + 1);
            list.setFont(&fonts::FreeMono9pt7b);
            list.setTextDatum(middle_left);
            list.setTextColor(C_APP);
            list.drawString(fitIn(list, e.label, SCR_W - 52), 34, cy);
        } else {
            // A file on the SD card: a small record, then its folder and name.
            if (hi) {
                list.fillRoundRect(3, y + 2, SCR_W - 12, ROW_H - 4, 6, C_HI);
                list.drawRoundRect(3, y + 2, SCR_W - 12, ROW_H - 4, 6, C_FG);
            }
            record(list, 17, cy, 7);
            String shown = folder.isEmpty() ? e.label : e.label.substring(folder.length() + 1);  // inside the open folder
            int cut = shown.lastIndexOf('/');
            String dir = cut >= 0 ? shown.substring(0, cut + 1) : "";
            String name = shown.substring(cut + 1);
            list.setTextDatum(middle_left);
            list.setTextColor(C_FG);
            list.drawString(dir, 34, cy);
            list.setTextColor(C_FG);
            int tag = 0;  // "update" at the right, for a new build of an installed app
            if (e.update) {
                list.setTextDatum(middle_right);
                list.setTextColor(C_APP);
                list.drawString("update", SCR_W - 12, cy);
                tag = list.textWidth("update") + 8;
                list.setTextDatum(middle_left);
                list.setTextColor(C_FG);
            }
            list.drawString(fitIn(list, name, SCR_W - 52 - tag - list.textWidth(dir)), 34 + list.textWidth(dir), cy);
        }
    }
    if (view.empty()) {
        list.setTextDatum(middle_center);
        list.setTextColor(sdOk ? C_FG : C_ERR);
        list.drawString(sdOk ? "No apps on SD" : "No SD card", SCR_W / 2, LIST_HEIGHT / 2);
    }
    int ms = maxScroll();
    if (ms > 0) {
        int barH = std::max(16, LIST_HEIGHT * LIST_HEIGHT / (int)(view.size() * ROW_H));
        int barY = (LIST_HEIGHT - barH) * scrollY / ms;
        list.fillRect(SCR_W - 4, barY, 3, barH, C_DIM);
    }
    list.pushSprite(0, LIST_TOP);
}

// ---------- dialogs ----------

static bool confirm(const String &title, const String &name, const String &note, const char *okLabel) {
    M5.Display.fillRect(0, LIST_TOP, SCR_W, LIST_HEIGHT, C_BG);
    M5.Display.setFont(&fonts::FreeMono9pt7b);
    M5.Display.setTextDatum(middle_center);
    M5.Display.setTextColor(C_FG, C_BG);
    M5.Display.drawString(title, SCR_W / 2, 60);
    M5.Display.setTextColor(C_APP, C_BG);
    M5.Display.drawString(fit(name, SCR_W - 20), SCR_W / 2, 86);
    if (note.length()) {
        M5.Display.setTextColor(C_DIM, C_BG);
        M5.Display.drawString(fit(note, SCR_W - 20), SCR_W / 2, 116);
    }

    const int bw = 130, bh = 56, by = 160;
    M5.Display.drawRoundRect(20, by, bw, bh, 8, C_DIM);
    M5.Display.fillRoundRect(SCR_W - 20 - bw, by, bw, bh, 8, C_FG);
    M5.Display.setTextColor(C_FG, C_BG);
    M5.Display.drawString("Cancel", 20 + bw / 2, by + bh / 2);
    M5.Display.setTextColor(C_BG, C_FG);
    M5.Display.drawString(okLabel, SCR_W - 20 - bw / 2, by + bh / 2);

    while (M5.Touch.getCount() > 0) { M5.update(); delay(10); }  // let go of the list first
    for (;;) {
        M5.update();
        auto t = M5.Touch.getDetail();
        if (t.wasReleased() && t.y >= by - 10) return t.x > SCR_W / 2;
        delay(10);
    }
}

static void progress(size_t done, size_t total) {
    static int lastPct = -1;
    int pct = total ? done * 100 / total : 0;
    if (pct == lastPct) return;
    lastPct = pct;
    const int x = 20, y = 150, w = SCR_W - 40, h = 20;
    M5.Display.drawRect(x, y, w, h, C_DIM);
    M5.Display.fillRect(x + 2, y + 2, (w - 4) * pct / 100, h - 4, C_FG);
    M5.Display.setTextDatum(middle_center);
    M5.Display.setTextColor(C_FG, C_BG);
    M5.Display.drawString(String(pct) + "%  ", SCR_W / 2, y + 40);
}

// ---------- install ----------

// forceSlot >= 0 (from the serial "install" command) writes to that slot
// without asking and stays in the launcher afterwards.
static void install(const Entry &e, int forceSlot = -1) {
    File f = SD.open(e.path);
    if (!f) { message("Cannot open file", e.label.c_str(), C_ERR); delay(2000); return; }
    size_t size = f.size();
    size_t start = 0;

    // A merged image (bootloader + partition table + app) has the partition
    // table magic at 0x8000. The app itself starts at 0x10000.
    if (size > 0x10000) {
        uint8_t magic[2] = {0, 0};
        f.seek(0x8000);
        f.read(magic, 2);
        if (magic[0] == 0xAA && magic[1] == 0x50) start = 0x10000;
    }
    size -= start;

    String name = e.label.substring(e.label.lastIndexOf('/') + 1);
    int si = pickSlot(name, size);
    if (forceSlot >= 0) si = slots[forceSlot].part->size >= size ? forceSlot : -1;
    Serial.printf("install: %s size %u start 0x%x -> slot %d\n", e.path.c_str(), (unsigned)size, (unsigned)start, si);
    if (si < 0) { f.close(); message("App too big for any slot", nullptr, C_ERR); delay(2500); return; }

    String note;
    if (slots[si].name == name) note = "updates installed copy";
    else if (!slots[si].name.isEmpty()) note = "replaces " + slots[si].name;
    if (forceSlot < 0 && !confirm("Install and run", e.label, note, "Install")) { Serial.println("install: cancelled"); f.close(); return; }

    M5.Display.fillRect(0, LIST_TOP, SCR_W, LIST_HEIGHT, C_BG);
    M5.Display.setTextDatum(middle_center);
    M5.Display.setTextColor(C_FG, C_BG);
    M5.Display.drawString("Installing", SCR_W / 2, 90);
    M5.Display.drawString(fit(e.label, SCR_W - 20), SCR_W / 2, 114);

    // Forget the old app and mark the slot before writing, so an install cut
    // short (power lost, reset) is wiped at the next start.
    prefs.remove(key("n", si).c_str());
    slots[si].name = "";
    prefs.putInt("inst", si);

    esp_ota_handle_t h = 0;
    esp_err_t err = esp_ota_begin(slots[si].part, size, &h);
    static uint8_t buf[4096];
    size_t done = 0;
    f.seek(start);
    while (err == ESP_OK && done < size) {
        size_t n = f.read(buf, std::min(sizeof(buf), size - done));
        if (n == 0) { err = ESP_FAIL; break; }
        err = esp_ota_write(h, buf, n);
        done += n;
        progress(done, size);
    }
    f.close();
    if (err == ESP_OK) err = esp_ota_end(h);
    else if (h) esp_ota_abort(h);

    Serial.printf("install: wrote %u of %u: %s\n", (unsigned)done, (unsigned)size, esp_err_to_name(err));
    if (err != ESP_OK) {
        removeSlot(si);
        prefs.remove("inst");
        message("Install failed", esp_err_to_name(err), C_ERR);
        delay(3000);
        return;
    }
    // One copy per app: drop it from any other slot.
    for (size_t i = 0; i < slots.size(); i++)
        if ((int)i != si && slots[i].name == name) removeSlot(i);
    prefs.putString(key("n", si).c_str(), name);
    prefs.remove("inst");
    slots[si].name = name;
    esp_app_desc_t desc;  // its new build, so the file it came from is hidden again
    slots[si].hasSha = esp_ota_get_partition_description(slots[si].part, &desc) == ESP_OK;
    if (slots[si].hasSha) memcpy(slots[si].sha, desc.app_elf_sha256, sizeof slots[si].sha);
    if (forceSlot >= 0) { touchSlot(si); return; }
    runSlot(si);
}

// ---------- startup countdown ----------

// The start-up screen: a record spinning under the tonearm, the countdown as a ring around it,
// and the app about to play. frac is how far the countdown has gone, turn the record's angle.
static void drawSplash(M5Canvas &c, const String &name, int slot, float frac, int turn) {
    const int cx = SCR_W / 2 - 14, cy = 100, r = 58;
    c.fillScreen(C_BG);
    c.setTextDatum(top_center);
    c.setFont(&fonts::FreeMonoBold9pt7b);
    c.setTextColor(C_FG);
    c.drawString("JUKEBOX", SCR_W / 2, 6);

    c.fillArc(cx, cy, r + 9, r + 6, 0, 360, C_HI);                       // the countdown ring
    if (frac > 0) c.fillArc(cx, cy, r + 9, r + 6, -90, -90 + 360 * frac, C_FG);

    c.fillCircle(cx, cy, r, (uint32_t)0x101010);                                   // the record
    for (int k = r - 3, n = 0; k > r * 45 / 100; k -= 3, n++) c.drawCircle(cx, cy, k, n % 2 ? (uint32_t)0x1C1C1C : (uint32_t)0x262626);
    for (int a : {turn, turn + 180})                                    // light catching the grooves
        c.fillArc(cx, cy, r - 4, r * 50 / 100, a, a + 22, (uint32_t)0x383838);
    int lr = r * 36 / 100;
    c.fillCircle(cx, cy, lr, C_FG);                                      // the label
    c.setFont(&fonts::Font4);
    c.setTextDatum(middle_center);
    c.setTextColor(C_BG);
    c.drawNumber(slot + 1, cx, cy - 1);
    float t = (turn + 90) * DEG_TO_RAD;                                  // a mark on the label, turning with it
    c.fillCircle(cx + cosf(t) * (lr - 5), cy + sinf(t) * (lr - 5), 2, C_HI);
    c.fillCircle(cx, cy, 2, C_BG);                                       // spindle hole

    const int px = cx + r + 24, py = cy - r + 4;                         // the tonearm, resting on the grooves
    c.fillCircle(px, py, 9, (uint32_t)0x404040);
    c.fillCircle(px, py, 4, (uint32_t)0x808080);
    c.drawWideLine(px, py, px - 6, cy + 10, 3, (uint32_t)0x909090);
    c.drawWideLine(px - 6, cy + 10, cx + r / 2 + 6, cy + r / 3 + 4, 3, (uint32_t)0x909090);
    c.fillRoundRect(cx + r / 2 - 2, cy + r / 3, 12, 8, 2, (uint32_t)0xB0B0B0);

    c.setTextDatum(top_center);
    c.setFont(&fonts::Font2);
    c.setTextColor(C_DIM);
    c.drawString("NOW PLAYING", SCR_W / 2, 176);
    c.setFont(&fonts::FreeSansBold12pt7b);
    c.setTextColor(C_APP);
    c.drawString(fitIn(c, name, SCR_W - 20), SCR_W / 2, 192);
    c.setFont(&fonts::Font2);
    c.setTextColor(C_DIM);
    c.drawString("tap to stay in Jukebox", SCR_W / 2, 222);
}

// Returns true if the user tapped to stay in Jukebox.
static bool countdown(int slot) {
    M5Canvas c(&M5.Display);
    c.setPsram(true);
    c.setColorDepth(16);
    if (!c.createSprite(SCR_W, SCR_H)) return false;
    uint32_t t0 = millis();
    for (uint32_t t; (t = millis() - t0) < COUNTDOWN_MS;) {
        M5.update();
        if (M5.Touch.getCount() > 0) return true;
        drawSplash(c, slots[slot].name, slot, (float)t / COUNTDOWN_MS, t * 360 / 1500);
        c.pushSprite(0, 0);
    }
    return false;
}

// ---------- serial status ----------

static void printStatus() {
    Serial.printf("jukebox: display %dx%d rotation %d sd=%d last=%d\n", SCR_W, SCR_H, M5.Display.getRotation(), sdOk,
                  prefs.getInt("last", -1));
    for (size_t i = 0; i < slots.size(); i++)
        Serial.printf("  slot %u %s 0x%06lx %luK app=%d use=%lu %s\n", (unsigned)i, slots[i].part->label,
                      (unsigned long)slots[i].part->address, (unsigned long)(slots[i].part->size / 1024),
                      slotHasApp(slots[i]), (unsigned long)slots[i].lastUse, slots[i].name.c_str());
    for (auto &e : entries)
        Serial.printf("  %s %s\n", e.slot >= 0 ? "app " : e.update ? "upd " : "file", e.label.c_str());
}

// ---------- main ----------

void setup() {
    Serial.begin(115200);
    auto cfg = M5.config();
    M5.begin(cfg);
    if (M5.Display.width() < M5.Display.height()) M5.Display.setRotation(M5.Display.getRotation() ^ 1);
    SCR_W = M5.Display.width();
    SCR_H = M5.Display.height();
    LIST_HEIGHT = SCR_H - HEADER_H;
    M5.Display.setBrightness(160);
    prefs.begin("launcher", false);  // the original name: renaming it would forget every slot
    loadSlots();

    // Auto-start the last app only after power-on or the reset button.
    // After a USB or flasher reset, stay in the launcher.
    int last = prefs.getInt("last", -1);
    if (last < 0 || last >= (int)slots.size() || slots[last].name.isEmpty()) {
        last = -1;
        for (size_t i = 0; i < slots.size(); i++)  // fall back to any installed app
            if (!slots[i].name.isEmpty() && (last < 0 || slots[i].lastUse > slots[last].lastUse)) last = i;
    }
    bool coldStart = esp_reset_reason() == ESP_RST_POWERON;
    if (coldStart && last >= 0 && !countdown(last)) runSlot(last);
    while (M5.Touch.getCount() > 0) { M5.update(); delay(10); }  // wait for the tap to end

    M5.Display.fillScreen(C_BG);
    title();
    list.setColorDepth(16);
    list.createSprite(SCR_W, LIST_HEIGHT);

    SPI.begin(SD_SCK, SD_MISO, SD_MOSI, SD_CS);
    sdOk = SD.begin(SD_CS, SPI, 25000000);
    buildList();
    drawList();
    printStatus();
}

void loop() {
    if (Serial.available()) {
        // "install <slot 1-8> <path on SD>" installs into that slot;
        // anything else prints the status.
        String line = Serial.readStringUntil('\n');
        line.trim();
        if (line.startsWith("splash")) {  // shows the start-up screen without starting anything
            int i = std::max<int>(0, prefs.getInt("last", 0));
            M5Canvas c(&M5.Display);
            c.setPsram(true);
            c.setColorDepth(16);
            if (i < (int)slots.size() && c.createSprite(SCR_W, SCR_H)) {
                drawSplash(c, slots[i].name, i, 0.6f, 40);
                c.pushSprite(0, 0);
            }
            return;
        }
        if (line.startsWith("forget ")) {  // drops a slot's saved name, as an app clearing NVS would
            int n = line.substring(7).toInt();
            if (n >= 1 && n <= (int)slots.size()) prefs.remove(key("n", n - 1).c_str());
            return;
        }
        if (line.startsWith("name ")) {  // "name <slot> <name>" sets a slot's name, for apps flashed without Jukebox
            int sp = line.indexOf(' ', 5);
            int n = line.substring(5, sp).toInt();
            String name = sp > 0 ? line.substring(sp + 1) : "";
            name.trim();
            if (n >= 1 && n <= (int)slots.size() && name.length()) {
                prefs.putString(key("n", n - 1).c_str(), name);
                slots[n - 1].name = name;
                buildList();
                title();
                drawList();
            }
            return;
        }
        if (line == "list") { title(); drawList(); return; }
        if (line == "shot") {  // the screen as RGB565 rows, for screenshot.py in the TV apps' tools
            static uint16_t row[320];
            Serial.printf("SHOT %d %d\n", SCR_W, SCR_H);
            for (int y = 0; y < SCR_H; y++) {
                M5.Display.readRect(0, y, SCR_W, 1, row);
                Serial.write((const uint8_t *)row, SCR_W * 2);
            }
            Serial.flush();
            return;
        }
        if (line.startsWith("install ")) {
            int sp = line.indexOf(' ', 8);
            int n = line.substring(8, sp).toInt();
            String path = sp > 0 ? line.substring(sp + 1) : "";
            path.trim();
            if (n < 1 || n > (int)slots.size() || !path.startsWith("/") || !SD.exists(path)) {
                Serial.println("install: usage install <slot 1-8> </path/app.bin>, file must exist");
            } else {
                Entry e{path.substring(1, path.length() - 4), path, -1};
                install(e, n - 1);
                buildList();
                title();
                drawList();
            }
        }
        printStatus();
    }
    static bool touching = false, dragged = false, held = false;
    static int startY = 0, startScroll = 0;
    static uint32_t pressedAt = 0;

    M5.update();
    auto t = M5.Touch.getDetail();
    int idx = (t.y - LIST_TOP + scrollY) / ROW_H;
    bool onRow = t.y >= LIST_TOP && idx >= 0 && idx < (int)view.size();

    if (t.wasPressed()) {
        touching = true;
        dragged = held = false;
        startY = t.y;
        startScroll = scrollY;
        pressedAt = millis();
    } else if (touching && t.isPressed()) {
        int dy = t.y - startY;
        if (abs(dy) > 8) dragged = true;
        if (dragged) {
            scrollY = std::clamp(startScroll - dy, 0, maxScroll());
            drawList();
        } else if (!held && millis() - pressedAt > HOLD_MS && onRow && view[idx].slot >= 0) {
            // Long-press on an installed app: offer to remove it.
            held = true;
            drawList(idx);
            int si = view[idx].slot;
            if (confirm("Remove app", slots[si].name, "frees its slot", "Remove")) removeSlot(si);
            touching = false;
            buildList();
            title();
            drawList();
        }
    } else if (touching && t.wasReleased()) {
        touching = false;
        if (!dragged && !held && onRow) {
            drawList(idx);
            const Entry e = view[idx];
            Serial.printf("tap: row %d %s slot %d\n", idx, e.label.c_str(), e.slot);
            if (e.dir || e.back) {  // open the folder, or go back out
                folder = e.dir ? e.label : "";
                buildView();
                title();
                drawList();
                return;
            }
            if (e.slot >= 0) runSlot(e.slot);
            else install(e);
            buildList();
            title();
            drawList();
        }
    }
    delay(5);
}
