// calxfer: HP 3457A cal RAM backup and restore - a small FLTK window.
//
// Connect to a Prologix adapter (Ethernet or USB); read the meter's cal RAM (diagnostic ROM:
// one CALDUMP?, HP firmware: 224 PEEKs like WinGPIB); save it with a checksum trailer; open a
// backup (with or without a trailer) and check it; compare it with the meter; write it to a
// meter running the diagnostic ROM (ENT on the meter allows it).
#include <FL/Fl.H>
#include <FL/Fl_Box.H>
#include <FL/Fl_Button.H>
#include <FL/Fl_Check_Button.H>
#include <FL/Fl_Choice.H>
#include <FL/Fl_Double_Window.H>
#include <FL/Fl_Hold_Browser.H>
#include <FL/Fl_Input.H>
#include <FL/Fl_Int_Input.H>
#include <FL/Fl_Native_File_Chooser.H>
#include <FL/Fl_Text_Buffer.H>
#include <FL/Fl_Text_Display.H>
#include <FL/fl_ask.H>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

#include "calimage.hpp"
#include "meter.hpp"

using namespace cal;

namespace {

// Run fn on the GUI thread (from a worker).
void on_gui(std::function<void()> fn) {
    auto* p = new std::function<void()>(std::move(fn));
    Fl::awake([](void* d) {
        auto* f = static_cast<std::function<void()>*>(d);
        (*f)();
        delete f;
    }, p);
}

std::string addr4(int a) {
    char b[8];
    std::snprintf(b, sizeof b, "$%04X", a);
    return b;
}

class App {
public:
    App() {
        win_ = new Fl_Double_Window(820, 640, "HP 3457A cal backup / restore");
        int y = 10;
        iface_ = new Fl_Choice(80, y, 150, 25, "Adapter");
        iface_->add("Prologix Ethernet");
        iface_->add("Prologix USB");
        iface_->value(0);
        iface_->callback([](Fl_Widget*, void* d) { static_cast<App*>(d)->iface_changed(); }, this);
        host_ = new Fl_Input(290, y, 150, 25, "Host");
        host_->value("127.0.0.1");
        port_ = new Fl_Int_Input(490, y, 60, 25, "Port");
        port_->value("1234");
        gaddr_ = new Fl_Int_Input(610, y, 40, 25, "GPIB");
        gaddr_->value("22");
        connect_ = new Fl_Button(665, y, 145, 25, "Connect");
        connect_->callback([](Fl_Widget*, void* d) { static_cast<App*>(d)->do_connect(); }, this);
        y += 32;
        status_ = new Fl_Box(10, y, 800, 22, "Not connected. On the meter: diagnostic ROM, LOCAL in "
                                              "the PRESS KEYS window (\"HPIB ADRS 22\").");
        status_->align(FL_ALIGN_LEFT | FL_ALIGN_INSIDE);
        y += 30;

        read_ = new Fl_Button(10, y, 150, 28, "Read from meter");
        read_->callback([](Fl_Widget*, void* d) { static_cast<App*>(d)->do_read(); }, this);
        open_ = new Fl_Button(170, y, 120, 28, "Open file...");
        open_->callback([](Fl_Widget*, void* d) { static_cast<App*>(d)->do_open(); }, this);
        save_ = new Fl_Button(300, y, 120, 28, "Save as...");
        save_->callback([](Fl_Widget*, void* d) { static_cast<App*>(d)->do_save(); }, this);
        label_ = new Fl_Input(510, y, 300, 28, "File label");
        label_->tooltip("Free text saved in the backup file (e.g. the meter's serial number), "
                        "up to 32 characters");
        y += 38;

        write_ = new Fl_Button(10, y, 200, 28, "Write file to meter...");
        write_->labelcolor(FL_DARK_RED);
        write_->callback([](Fl_Widget*, void* d) { static_cast<App*>(d)->do_write(); }, this);
        keep_ = new Fl_Check_Button(220, y, 380, 28, "Keep the file's CALNUM (default: +1)");
        y += 36;

        src_ = new Fl_Box(10, y, 800, 22, "File: none");
        src_->align(FL_ALIGN_LEFT | FL_ALIGN_INSIDE);
        y += 26;

        table_ = new Fl_Hold_Browser(10, y, 800, 300);
        static int widths[] = {130, 70, 70, 130, 130, 0};
        table_->column_widths(widths);
        table_->column_char('\t');
        table_->textfont(FL_COURIER);
        y += 306;

        logbuf_ = new Fl_Text_Buffer();
        log_ = new Fl_Text_Display(10, y, 800, 640 - y - 10);
        log_->buffer(logbuf_);
        log_->textfont(FL_COURIER);
        log_->textsize(12);
        win_->resizable(table_);
        win_->end();
        refresh();
    }

    void show(int argc, char** argv) { win_->show(argc, argv); }

private:
    // ---- state (GUI thread only) ----
    std::unique_ptr<Meter> meter_;
    std::optional<Image> file_;          // from a file
    Trailer file_tr_;
    std::string file_name_;
    std::optional<Image> mtr_;           // last read from the meter
    std::atomic<bool> busy_{false};

    Fl_Double_Window* win_;
    Fl_Choice* iface_;
    Fl_Input *host_, *label_;
    Fl_Int_Input *port_, *gaddr_;
    Fl_Button *connect_, *read_, *open_, *save_, *write_;
    Fl_Check_Button* keep_;
    Fl_Box *status_, *src_;
    Fl_Hold_Browser* table_;
    Fl_Text_Buffer* logbuf_;
    Fl_Text_Display* log_;

    void log(const std::string& s) {
        logbuf_->append((s + "\n").c_str());
        log_->insert_position(logbuf_->length());
        log_->show_insert_position();
    }

    void iface_changed() {
        bool usb = iface_->value() == 1;
        host_->label(usb ? "Serial" : "Host");
        host_->value(usb ?
#ifdef _WIN32
                         "COM3"
#else
                         "/dev/ttyUSB0"
#endif
                         : "127.0.0.1");
        if (usb) port_->deactivate(); else port_->activate();
        win_->redraw();
    }

    bool diag() const { return meter_ && meter_->rom() == Meter::Rom::Diag; }
    bool file_ok() const { return file_ && validate(*file_).empty(); }

    void refresh() {
        bool idle = !busy_;
        auto en = [&](Fl_Widget* w, bool on) { if (on) w->activate(); else w->deactivate(); };
        en(connect_, idle);
        en(read_, idle && meter_);
        en(open_, idle);
        en(save_, idle && (mtr_ || file_));
        en(write_, idle && diag() && file_ok());
        en(keep_, idle);
        fill_table();
        win_->redraw();
    }

    // one row per item: name, address, length, file check, meter vs file
    void fill_table() {
        table_->clear();
        table_->add("@bItem\t@bAddress\t@bBytes\t@bFile\t@bMeter");
        std::vector<Item> all = items();
        all.push_back(calnum_item());
        for (const auto& it : all) {
            std::string f = "-", m = "-";
            if (file_) f = it.kind == Item::Raw ? std::to_string(calnum(*file_))
                                                : (item_ok(*file_, it) ? "ok" : "@C1BAD");
            if (mtr_) {
                if (it.kind == Item::Raw)
                    m = std::to_string(calnum(*mtr_));
                else if (!item_ok(*mtr_, it))
                    m = "@C1BAD";
                else
                    m = "ok";
                if (file_ && it.kind != Item::Raw &&
                    !std::equal(file_->begin() + it.addr, file_->begin() + it.addr + it.len,
                                mtr_->begin() + it.addr))
                    m += "  @C4differs";
            }
            table_->add((it.name + "\t" + addr4(it.addr) + "\t" + std::to_string(it.len) + "\t" +
                         f + "\t" + m).c_str());
        }
    }

    // run work() on a worker thread; done() on the GUI thread afterwards
    void run(const std::string& what, std::function<void()> work, std::function<void()> done = {}) {
        if (busy_) return;
        busy_ = true;
        refresh();
        log(what + " ...");
        std::thread([this, work, done, what] {
            std::string err;
            try {
                work();
            } catch (std::exception& e) {
                err = e.what();
            }
            on_gui([this, err, done, what] {
                busy_ = false;
                if (!err.empty()) {
                    log("ERROR: " + err);
                    fl_alert("%s failed:\n%s", what.c_str(), err.c_str());
                } else if (done) {
                    done();
                }
                refresh();
            });
        }).detach();
    }

    void do_connect() {
        bool usb = iface_->value() == 1;
        std::string h = host_->value();
        int port = std::atoi(port_->value()), ga = std::atoi(gaddr_->value());
        meter_.reset();
        mtr_.reset();
        auto result = std::make_shared<std::unique_ptr<Meter>>();
        auto id = std::make_shared<std::string>();
        run("Connecting to " + h, [=] {
            auto link = usb ? open_serial(h) : open_tcp(h, port);
            auto m = std::make_unique<Meter>(std::move(link), ga);
            *id = m->ident();
            *result = std::move(m);
        }, [=] {
            meter_ = std::move(*result);
            std::string kind = diag() ? "diagnostic ROM in HP-IB mode: read and write"
                                      : meter_->rom() == Meter::Rom::HpFirmware
                                            ? "HP firmware: read only (224 PEEKs, ~1 min)"
                                            : "unknown instrument";
            std::string s = "Connected: " + *id + "  (" + kind + ")";
            status_->copy_label(s.c_str());
            log(s);
        });
    }

    void do_read() {
        auto img = std::make_shared<Image>();
        Meter* m = meter_.get();
        run("Reading the cal RAM", [=] {
            *img = m->read_cal([this](int d, int n) {
                if (n > 1 && d % 16 == 0)
                    on_gui([this, d, n] { log("  " + std::to_string(d) + "/" + std::to_string(n)); });
            });
        }, [=] {
            mtr_ = *img;
            auto bad = validate(*img);
            log("Read: CALNUM " + std::to_string(calnum(*img)) + ", " +
                std::to_string(items().size() - bad.size()) + " of " +
                std::to_string(items().size()) + " items valid.");
            for (auto& s : bad) log("  BAD " + s);
            if (!file_) log("Save it with 'Save as...'.");
        });
    }

    void do_open() {
        Fl_Native_File_Chooser fc;
        fc.title("Open a 3457A cal backup");
        fc.type(Fl_Native_File_Chooser::BROWSE_FILE);
        fc.filter("Cal backups\t*.bin\nAll files\t*");
        if (fc.show() != 0) return;
        open_path(fc.filename());
    }

public:
    void open_path(const std::string& path) {
        auto f = load_file(path);
        if (!f.ok) {
            log("REFUSED " + path + ": " + f.error);
            fl_alert("This file can't be used:\n%s", f.error.c_str());
            return;
        }
        file_ = f.img;
        file_tr_ = f.tr;
        file_name_ = path;
        auto bad = validate(f.img);
        std::string s = "File: " + file_name_ + "  -  " +
                        (f.tr.present ? "file checksum OK, written " + f.tr.written +
                                            (f.tr.label.empty() ? "" : ", \"" + f.tr.label + "\"")
                                      : std::string("no file checksum (WinGPIB format)")) +
                        "  -  " + (bad.empty() ? "all items valid" : std::to_string(bad.size()) +
                                                                        " BAD item(s): not writable");
        src_->copy_label(s.c_str());
        log(s);
        for (auto& b : bad) log("  BAD " + b);
        if (!f.tr.label.empty()) label_->value(f.tr.label.c_str());
        refresh();
    }

private:

    void do_save() {
        const Image& img = mtr_ ? *mtr_ : *file_;
        Fl_Native_File_Chooser fc;
        fc.title("Save the cal backup");
        fc.type(Fl_Native_File_Chooser::BROWSE_SAVE_FILE);
        fc.options(Fl_Native_File_Chooser::SAVEAS_CONFIRM | Fl_Native_File_Chooser::USE_FILTER_EXT);
        fc.filter("Cal backups\t*.bin");
        std::string stamp = utc_now_iso().substr(0, 10);
        std::string def = "3457A_cal_" + stamp + ".bin";
        fc.preset_file(def.c_str());
        if (fc.show() != 0) return;
        int flags = mtr_ && meter_ ? (diag() ? VIA_DIAG : VIA_HP_FIRMWARE) : file_tr_.flags;
        std::string err;
        if (!save_file(fc.filename(), make_file(img, flags, label_->value(), utc_now_iso()), err)) {
            fl_alert("%s", err.c_str());
            return;
        }
        log(std::string("Saved ") + fc.filename() + " (448 bytes + checksum trailer, " +
            (mtr_ ? "from the meter" : "from the open file") + ")");
    }

    void do_write() {
        if (!file_ok() || !diag()) return;
        Image cur = mtr_ ? *mtr_ : Image{};
        if (!mtr_) {
            fl_alert("Read from the meter first, so the change can be shown.");
            return;
        }
        bool keep = keep_->value() != 0;
        Plan p = plan_restore(cur, *file_, keep);
        if (p.differing.empty()) {
            log("The meter already holds the file's cal records: nothing to write.");
            fl_message("The meter already holds the file's cal records.\nNothing to write.");
            return;
        }
        std::string list;
        for (auto& it : p.differing) list += "  " + it.name + "  " + addr4(it.addr) + "\n";
        std::string msg =
            "Write " + std::to_string(p.writes.size()) + " item(s) into the meter's protected cal RAM?\n\n" +
            list + "  CALNUM -> " + std::to_string(calnum(p.want)) + "\n\n" +
            "The meter will show LOAD nn REC? - press ENT on the meter to allow it.\n\n"
            "This is a PROPOSAL under review: use it on the emulator until it has been "
            "proven on a real meter. Keep your backup files.";
        if (fl_choice("%s", "Cancel", "Write", nullptr, msg.c_str()) != 1) return;
        Image img = *file_;
        Meter* m = meter_.get();
        auto now = std::make_shared<Image>();
        run("Writing " + std::to_string(p.writes.size()) + " item(s)", [=] {
            *now = m->restore(img, {keep}, [this](const std::string& s) { on_gui([this, s] { log(s); }); });
        }, [=] {
            mtr_ = *now;
            log("Done.");
        });
    }
};

}  // namespace

int main(int argc, char** argv) {
    Fl::lock();                          // enables Fl::awake from the worker threads
    App app;
    int i = 1;
    Fl::args(argc, argv, i);             // FLTK's own switches; then an optional backup file
    app.show(argc, argv);
    if (i < argc) app.open_path(argv[i]);
    return Fl::run();
}
