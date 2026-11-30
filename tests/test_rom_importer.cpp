#include "rom_importer.hpp"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#define RMEXE_CHECK(cond)                                                               \
    do {                                                                                \
        if (!(cond)) {                                                                  \
            std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << ": " #cond "\n";  \
            std::exit(1);                                                               \
        }                                                                               \
    } while (0)

namespace {

void push16(std::vector<uint8_t>& b, uint16_t v) {
    b.push_back(static_cast<uint8_t>(v & 0xFF));
    b.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
}

void push32(std::vector<uint8_t>& b, uint32_t v) {
    b.push_back(static_cast<uint8_t>(v & 0xFF));
    b.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    b.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
    b.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
}

struct ZipInputEntry {
    std::string name;
    std::vector<uint8_t> data;
    bool deflate = false;
};

std::vector<uint8_t> build_zip(const std::vector<ZipInputEntry>& entries) {
    std::vector<uint8_t> out;
    struct CdRec {
        std::string name;
        uint16_t method;
        uint32_t crc;
        uint32_t comp;
        uint32_t uncomp;
        uint32_t lhoff;
    };
    std::vector<CdRec> cds;

    for (const auto& e : entries) {
        std::vector<uint8_t> payload = e.data;
        uint16_t method = 0;
        if (e.deflate) {
            z_stream zs{};
            RMEXE_CHECK(deflateInit2(&zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY) == Z_OK);
            std::vector<uint8_t> comp(deflateBound(&zs, static_cast<uLong>(e.data.size())) + 64);
            zs.next_in = const_cast<Bytef*>(e.data.data());
            zs.avail_in = static_cast<uInt>(e.data.size());
            zs.next_out = comp.data();
            zs.avail_out = static_cast<uInt>(comp.size());
            int ret = deflate(&zs, Z_FINISH);
            RMEXE_CHECK(ret == Z_STREAM_END);
            comp.resize(zs.total_out);
            deflateEnd(&zs);
            payload = std::move(comp);
            method = 8;
        }
        uint32_t crc = static_cast<uint32_t>(crc32(0L, e.data.data(), static_cast<uInt>(e.data.size())));
        uint32_t lhoff = static_cast<uint32_t>(out.size());
        push32(out, 0x04034b50u);
        push16(out, 20);
        push16(out, 0);
        push16(out, method);
        push16(out, 0);
        push16(out, 0);
        push32(out, crc);
        push32(out, static_cast<uint32_t>(payload.size()));
        push32(out, static_cast<uint32_t>(e.data.size()));
        push16(out, static_cast<uint16_t>(e.name.size()));
        push16(out, 0);
        out.insert(out.end(), e.name.begin(), e.name.end());
        out.insert(out.end(), payload.begin(), payload.end());
        cds.push_back({e.name, method, crc, static_cast<uint32_t>(payload.size()), static_cast<uint32_t>(e.data.size()), lhoff});
    }

    uint32_t cd_off = static_cast<uint32_t>(out.size());
    for (const auto& c : cds) {
        push32(out, 0x02014b50u);
        push16(out, 20);
        push16(out, 20);
        push16(out, 0);
        push16(out, c.method);
        push16(out, 0);
        push16(out, 0);
        push32(out, c.crc);
        push32(out, c.comp);
        push32(out, c.uncomp);
        push16(out, static_cast<uint16_t>(c.name.size()));
        push16(out, 0);
        push16(out, 0);
        push16(out, 0);
        push16(out, 0);
        push32(out, 0);
        push32(out, c.lhoff);
        out.insert(out.end(), c.name.begin(), c.name.end());
    }
    uint32_t cd_sz = static_cast<uint32_t>(out.size()) - cd_off;
    push32(out, 0x06054b50u);
    push16(out, 0);
    push16(out, 0);
    push16(out, static_cast<uint16_t>(cds.size()));
    push16(out, static_cast<uint16_t>(cds.size()));
    push32(out, cd_sz);
    push32(out, cd_off);
    push16(out, 0);
    return out;
}

std::vector<uint8_t> make_fake_jar(bool is_lon, bool is_en, bool deflate) {
    std::vector<ZipInputEntry> es;
    es.push_back({"app/AppMain.class", {0xCA, 0xFE, 0xBA, 0xBE}, deflate});
    if (!is_lon) {
        es.push_back({"app/Mail.class", {0xCA, 0xFE, 0xBA, 0xBE}, deflate});
    }
    if (is_en) {
        std::string txt = "New Game Continue Network Battle MegaMan";
        es.push_back({"data/new/sys_mes2.dat", std::vector<uint8_t>(txt.begin(), txt.end()), deflate});
    } else {
        // Shift-JIS bytes (>= 0x80)
        std::vector<uint8_t> sjis = {0x83, 0x8D, 0x83, 0x62, 0x83, 0x4E, 0x83, 0x7D, 0x83, 0x93};
        es.push_back({"data/new/sys_mes2.dat", sjis, deflate});
    }
    return build_zip(es);
}

std::vector<uint8_t> make_fake_sp(bool is_lon, bool is_en, bool with_doja_header) {
    size_t off = with_doja_header ? 64u : 0u;
    size_t total = with_doja_header ? (is_lon ? 512064u : 511964u) : (is_lon ? 512000u : 511900u);
    std::vector<uint8_t> sp(total, 0u);
    const char* ver = is_lon ? "10001" : "10000";
    std::memcpy(sp.data() + off + 410624u, ver, 5);

    // Populate representative 4-letter ASCII word count (JP ~500, EN ~1450)
    size_t words = is_en ? 1450u : 500u;
    const char word[] = "TEST ";
    for (size_t i = 0; i < words; ++i) {
        std::memcpy(sp.data() + off + i * 5u, word, 5);
    }
    return sp;
}

void write_file(const std::filesystem::path& p, const std::vector<uint8_t>& data) {
    std::filesystem::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    RMEXE_CHECK(f.good());
    f.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    RMEXE_CHECK(f.good());
}

void run_tests() {
    namespace fs = std::filesystem;
    namespace ri = rmexe::rom_import;

    fs::path tmp = fs::temp_directory_path() / "rmexe_test_rom_importer";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp);

    // Test 1: Single outer ZIP containing all 4 games (with DEFLATE & STORE, plus junk & .orig.sp)
    {
        fs::path dest = tmp / "case1_zip";
        std::vector<ZipInputEntry> pack;
        pack.push_back({"random_name_1.jar", make_fake_jar(false, false, true), true});
        pack.push_back({"random_name_2.jar", make_fake_jar(false, true, false), true});
        pack.push_back({"sub/random_3.jar",  make_fake_jar(true, false, true), false});
        pack.push_back({"sub/random_4.jar",  make_fake_jar(true, true, true), true});
        pack.push_back({"a.sp",              make_fake_sp(false, false, true), true});
        pack.push_back({"b.sp",              make_fake_sp(false, true, false), true});
        pack.push_back({"c.sp",              make_fake_sp(true, false, true), false});
        pack.push_back({"d.sp",              make_fake_sp(true, true, true), true});
        // Junk & ignored files
        pack.push_back({"__MACOSX/._PoN.jar", make_fake_jar(false, false, false), false});
        pack.push_back({"PoN.orig.sp",        make_fake_sp(false, false, true), false});
        pack.push_back({"README.txt",         {'h', 'i'}, false});

        fs::path zip_path = tmp / "all_roms.zip";
        write_file(zip_path, build_zip(pack));

        ri::ImportResult res = ri::import_rom_paths({zip_path.string()}, dest.string(), ri::RomSlot::Auto);
        RMEXE_CHECK(res.imported_jars == 4);
        RMEXE_CHECK(res.imported_sps == 4);
        RMEXE_CHECK(res.errors == 0);
        for (int s = 0; s < 4; ++s) {
            const auto& m = ri::slot_meta(static_cast<ri::RomSlot>(s));
            RMEXE_CHECK(res.slot_jar_imported[s]);
            RMEXE_CHECK(res.slot_sp_imported[s]);
            RMEXE_CHECK(fs::is_regular_file(dest / m.jar_rel));
            RMEXE_CHECK(fs::is_regular_file(dest / m.sp_rel));
        }
        RMEXE_CHECK(res.summary.find("4 READY!") != std::string::npos);
    }

    // Test 2: Step-by-step JAR then SP import reports helpful next step
    {
        fs::path dest = tmp / "case2_step";
        fs::path jar_p = tmp / "my_pon.jar";
        fs::path sp_p = tmp / "my_pon.sp";
        write_file(jar_p, make_fake_jar(false, false, true));
        write_file(sp_p, make_fake_sp(false, false, true));

        ri::ImportResult r1 = ri::import_rom_paths({jar_p.string()}, dest.string(), ri::RomSlot::PoN_JP);
        RMEXE_CHECK(r1.imported_jars == 1 && r1.imported_sps == 0);
        RMEXE_CHECK(r1.summary == "IMPORTED PON JP JAR - NOW SELECT PON.SP");

        ri::ImportResult r2 = ri::import_rom_paths({sp_p.string()}, dest.string(), ri::RomSlot::PoN_JP);
        RMEXE_CHECK(r2.imported_jars == 0 && r2.imported_sps == 1);
        RMEXE_CHECK(r2.summary == "IMPORTED PON JP (READY TO PLAY!)");
    }

    // Test 3: JP .sp placed inside bare "PoN/sp/PoN.sp" is still classified as JP by content!
    {
        fs::path dest = tmp / "case3_bare_dir";
        fs::path src_dir = tmp / "misleading_src";
        write_file(src_dir / "PoN" / "sp" / "PoN.sp", make_fake_sp(false, false, true));
        write_file(src_dir / "PoN" / "bin" / "PoN.jar", make_fake_jar(false, false, true));

        ri::ImportResult r = ri::import_rom_paths({src_dir.string()}, dest.string(), ri::RomSlot::Auto);
        RMEXE_CHECK(r.imported_jars == 1 && r.imported_sps == 1);
        RMEXE_CHECK(r.slot_jar_imported[static_cast<int>(ri::RomSlot::PoN_JP)]);
        RMEXE_CHECK(r.slot_sp_imported[static_cast<int>(ri::RomSlot::PoN_JP)]);
        RMEXE_CHECK(!r.slot_jar_imported[static_cast<int>(ri::RomSlot::PoN_EN)]);
        RMEXE_CHECK(!r.slot_sp_imported[static_cast<int>(ri::RomSlot::PoN_EN)]);
    }

    // Test 4: Invalid/unrelated file rejected cleanly
    {
        fs::path dest = tmp / "case4_invalid";
        fs::path bad = tmp / "not_a_rom.zip";
        write_file(bad, build_zip({{"hello.txt", {'a', 'b', 'c'}, false}}));

        ri::ImportResult r = ri::import_rom_paths({bad.string()}, dest.string(), ri::RomSlot::Auto);
        RMEXE_CHECK(r.imported_jars == 0 && r.imported_sps == 0);
        RMEXE_CHECK(r.summary == "NO VALID PON/LON .JAR/.SP/.ZIP FOUND");
    }

    fs::remove_all(tmp, ec);
    std::cout << "[PASS] test_rom_importer: all 4 test suites passed.\n";
}

} // namespace

int main() {
    run_tests();
    return 0;
}
