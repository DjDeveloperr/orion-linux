#define ENABLE_VERBOSE_LOGS 0

#include <src/zipper.h>
#include <zip.h>
#include <src/defer.h>
#include <src/memory.h>
#include <algorithm>
#include <cstdarg>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <vector>

namespace {

bool
is_ignored_macos_segment(const std::string& segment)
{
    if (segment == "__MACOSX" || segment == ".DS_Store" || segment == "_CodeSignature") {
        return true;
    }
    if (segment.size() >= 2 && segment[0] == '.' && segment[1] == '_') {
        return true;
    }
    return false;
}

bool
is_zip_signature(const unsigned char magic[4])
{
    return magic[0] == 'P' && magic[1] == 'K'
        && ((magic[2] == 0x03 && magic[3] == 0x04)
            || (magic[2] == 0x05 && magic[3] == 0x06)
            || (magic[2] == 0x07 && magic[3] == 0x08));
}

orion::Error
offset_for_file(const std::string& filepath, uint64_t* out_offset)
{
    *out_offset = 0;

    std::error_code ec;
    const uint64_t file_size = std::filesystem::file_size(filepath, ec);
    if (ec) {
        RAISE(orion::ErrorCode::io, "failed to stat archive '%s': %s", filepath.c_str(), ec.message().c_str());
    }

    UNIQUE_PTR(FILE, fclose) f (fopen(filepath.c_str(), "rb"));
    if (!f) {
        RAISE(orion::ErrorCode::io, "failed to open archive '%s'", filepath.c_str());
    }

    unsigned char magic[4] = {};
    if (fread(magic, 1, 4, f.get()) != 4) {
        RAISE(orion::ErrorCode::io, "archive '%s' is empty or truncated", filepath.c_str());
    }

    if (memcmp(magic, "Cr24", 4) != 0) {
        SUCCEED();
    }

    uint32_t version = 0;
    if (fread(&version, sizeof(version), 1, f.get()) != 1) {
        RAISE(orion::ErrorCode::io, "truncated CRX header in '%s'", filepath.c_str());
    }

    uint64_t offset = 0;
    if (version == 2) {
        uint32_t pubkey_len = 0;
        uint32_t sig_len = 0;
        if (fread(&pubkey_len, sizeof(pubkey_len), 1, f.get()) != 1
            || fread(&sig_len, sizeof(sig_len), 1, f.get()) != 1) {
            RAISE(orion::ErrorCode::io, "truncated CRX2 header in '%s'", filepath.c_str());
        }
        offset = uint64_t(16) + uint64_t(pubkey_len) + uint64_t(sig_len);
    } else if (version == 3) {
        uint32_t header_len = 0;
        if (fread(&header_len, sizeof(header_len), 1, f.get()) != 1) {
            RAISE(orion::ErrorCode::io, "truncated CRX3 header in '%s'", filepath.c_str());
        }
        offset = uint64_t(12) + uint64_t(header_len);
    } else {
        RAISE(orion::ErrorCode::io, "unsupported CRX version %u in '%s'", version, filepath.c_str());
    }

    if (offset + 4 > file_size) {
        RAISE(orion::ErrorCode::io, "CRX%u header offset %llu exceeds archive size %llu in '%s'",
            version,
            static_cast<unsigned long long>(offset),
            static_cast<unsigned long long>(file_size),
            filepath.c_str());
    }

    if (fseeko(f.get(), static_cast<off_t>(offset), SEEK_SET) != 0) {
        RAISE(orion::ErrorCode::io, "failed to seek to ZIP payload in CRX '%s'", filepath.c_str());
    }

    unsigned char zip_magic[4] = {};
    if (fread(zip_magic, 1, 4, f.get()) != 4 || !is_zip_signature(zip_magic)) {
        RAISE(orion::ErrorCode::io, "CRX%u archive '%s' does not contain a valid ZIP payload", version, filepath.c_str());
    }

    *out_offset = offset;
    SUCCEED();
}

} // namespace

namespace orion {

struct ZipperImpl {
};

std::shared_ptr<Zipper>
Zipper::create()
{
    auto self = std::shared_ptr<Zipper>(new Zipper);
    log_verbose("Zipper::create");
    self->m_impl = std::make_unique<ZipperImpl>();
    return self;
}

void
Zipper::close()
{
    log_verbose("Zipper::close");
}

Zipper::~Zipper()
{
    log_verbose("Zipper::~Zipper");
    close();
}

#define RAISE_ZIP_ERROR(err_code, format, ...) \
    do { \
        zip_error_t error__{}; /* the var name can be made more distinct using __LINE__ trick */ \
        zip_error_init_with_code(&error__, err_code); \
        defer([&error__]{ zip_error_fini(&error__); }); \
        RAISE(ErrorCode::io, \
            (std::string("libzip failed: ") + sprintf_to_string(format, ##__VA_ARGS__) + ": %s").c_str(), \
            zip_error_strerror(&error__) \
        ); \
    } while (0)

#define ZIP_ERROR(err_code, format, ...) \
    do { \
        zip_error_t error__{}; /* the var name can be made more distinct using __LINE__ trick */ \
        zip_error_init_with_code(&error__, err_code); \
        defer([&error__]{ zip_error_fini(&error__); }); \
        log_error((std::string("libzip failed: ") + sprintf_to_string(format, ##__VA_ARGS__) + ": %s").c_str(), \
            zip_error_strerror(&error__) \
        ); \
    } while (0)

Error
create_error(zip_error_t* error, const char* format, ...)
{
    va_list args;
    va_start(args, format);
    auto err = MAKE_ERROR(ErrorCode::io, (sprintf_to_string(format, args) + ": " + zip_error_strerror(error)).c_str());
    va_end(args);
    return err;
}

void
insert_path(Zipper::Node* root, const std::string& raw_path, std::vector<uint8_t> data, bool is_dir)
{
    std::string normalized = raw_path;
    std::replace(normalized.begin(), normalized.end(), '\\', '/');

    std::stringstream ss(normalized);
    std::string part;
    std::vector<std::string> parts;
    while (std::getline(ss, part, '/')) {
        if (part.empty() || part == ".") {
            continue;
        }
        if (part == "..") {
            return; // refuse path traversal entries
        }
        if (is_ignored_macos_segment(part)) {
            return;
        }
        parts.push_back(std::move(part));
    }

    if (parts.empty()) {
        return;
    }

    Zipper::Node* current = root;
    for (size_t i = 0; i < parts.size(); i++) {
        const std::string& name = parts[i];
        bool last = (i == parts.size() - 1);

        auto it = current->children.find(name);
        if (it == current->children.end()) {
            auto child = std::make_unique<Zipper::Node>();
            child->is_dir = !last ? true : is_dir;
            it = current->children.emplace(name, std::move(child)).first;
        } else if (!last) {
            it->second->is_dir = true;
        }

        current = it->second.get();

        if (last && !is_dir) {
            current->is_dir = false;
            current->file_data = std::move(data);
        }
    }
}

// Recursively print tree
void
print_tree(const Zipper::Node* node, const std::string& prefix = "")
{
    for (auto& [name, child] : node->children) {
        if (child->is_dir) {
            std::cout << prefix << "[DIR] " << name << "\n";
            print_tree(child.get(), prefix + "  ");
        } else {
            std::cout << prefix << "[FILE] " << name 
                << " (" << child->file_data.size() << " bytes)\n";
        }
    }
}

static Error
extract_directory_to_memory(const std::filesystem::path& root_dir, Zipper::Node* root)
{
    root->is_dir = true;
    root->children.clear();
    root->file_data.clear();

    std::error_code ec;
    int file_count = 0;
    std::filesystem::recursive_directory_iterator it(
        root_dir,
        std::filesystem::directory_options::skip_permission_denied,
        ec);
    if (ec) {
        RAISE(ErrorCode::io, "failed to open directory '%s': %s",
            root_dir.string().c_str(), ec.message().c_str());
    }

    const std::filesystem::recursive_directory_iterator end;
    for (; it != end; it.increment(ec)) {
        if (ec) {
            ec.clear();
            continue;
        }

        const std::filesystem::path entry_path = it->path();
        const std::string filename = entry_path.filename().string();
        if (is_ignored_macos_segment(filename)) {
            if (it->is_directory(ec)) {
                it.disable_recursion_pending();
            }
            ec.clear();
            continue;
        }

        if (it->is_symlink(ec)) {
            ec.clear();
            continue;
        }
        ec.clear();

        const std::filesystem::path rel_path = std::filesystem::relative(entry_path, root_dir, ec);
        if (ec || rel_path.empty()) {
            ec.clear();
            continue;
        }

        if (it->is_directory(ec)) {
            ec.clear();
            insert_path(root, rel_path.generic_string(), {}, true);
            continue;
        }
        ec.clear();

        if (!it->is_regular_file(ec)) {
            ec.clear();
            continue;
        }
        ec.clear();

        const uint64_t size = std::filesystem::file_size(entry_path, ec);
        if (ec) {
            RAISE(ErrorCode::io, "failed to stat file '%s': %s",
                entry_path.string().c_str(), ec.message().c_str());
        }

        std::ifstream input(entry_path, std::ios::binary);
        if (!input) {
            RAISE(ErrorCode::io, "failed to open file '%s'", entry_path.string().c_str());
        }

        std::vector<uint8_t> buffer(static_cast<size_t>(size));
        if (!buffer.empty()) {
            input.read(reinterpret_cast<char*>(buffer.data()), static_cast<std::streamsize>(buffer.size()));
            if (!input || static_cast<size_t>(input.gcount()) != buffer.size()) {
                RAISE(ErrorCode::io, "failed to read file '%s'", entry_path.string().c_str());
            }
        }

        insert_path(root, rel_path.generic_string(), std::move(buffer), false);
        file_count++;
    }

    log_verbose("Zipper::extract_directory_to_memory: %s (files: %d)",
        root_dir.string().c_str(), file_count);
    SUCCEED();
}

Error
Zipper::extract_to_memory(const std::string& zip_path, Node* root)
{
    log_verbose("Zipper::extract_to_memory: %s", zip_path.c_str());
    if (!root) {
        RAISE(ErrorCode::argument, "root node is null");
    }

    std::error_code fs_ec;
    if (std::filesystem::is_directory(zip_path, fs_ec)) {
        return extract_directory_to_memory(zip_path, root);
    }

    uint64_t offset = 0;
    VERIFY(offset_for_file(zip_path, &offset));

    zip_error_t ziperror;
    zip_error_init(&ziperror);
    defer([&ziperror]{ zip_error_fini(&ziperror); });

    zip_source_t* source = zip_source_file_create(
        zip_path.c_str(),
        static_cast<zip_uint64_t>(offset),
        -1,
        &ziperror);
    if (!source) {
        RAISE(ErrorCode::io, "failed to create archive source for '%s': %s",
            zip_path.c_str(), zip_error_strerror(&ziperror));
    }

    zip_t* archive = zip_open_from_source(source, ZIP_RDONLY, &ziperror);
    if (!archive) {
        zip_source_free(source);
        RAISE(ErrorCode::io, "failed to open archive '%s': %s",
            zip_path.c_str(), zip_error_strerror(&ziperror));
    }

    defer([&archive, zip_path]{
        int err = zip_close(archive);
        if (err != 0) {
            ZIP_ERROR(err, "failed to close archive: %s", zip_path.c_str());
        }
    });

    root->is_dir = true;
    root->children.clear();
    root->file_data.clear();
    int file_count = 0;

    zip_int64_t num_entries = zip_get_num_entries(archive, 0);
    if (num_entries < 0) {
        return create_error(zip_get_error(archive), "failed to enumerate entries in '%s'", zip_path.c_str());
    }

    for (zip_uint64_t i = 0; i < static_cast<zip_uint64_t>(num_entries); i++) {
        struct zip_stat st{};
        zip_stat_init(&st);
        if (zip_stat_index(archive, i, 0, &st) != 0) {
            return create_error(zip_get_error(archive), "failed to stat entry at index %zu", i);
        }

        if (!st.name || st.name[0] == '\0') {
            continue;
        }
        std::string name = st.name;

        if (name.back() == '/' || name.back() == '\\') {
            insert_path(root, name, {}, true);
            continue;
        }

        zip_file_t* file = zip_fopen_index(archive, i, 0);
        if (!file) {
            return create_error(zip_get_error(archive), "failed to open file: %s", name.c_str());
        }

        std::vector<uint8_t> buffer(st.size);
        zip_int64_t bytes_read = 0;
        if (!buffer.empty()) {
            bytes_read = zip_fread(file, buffer.data(), buffer.size());
        }
        int err = zip_fclose(file);
        if (err != 0) {
            ZIP_ERROR(err, "failed to close file: %s", zip_path.c_str());
        }

        if (bytes_read < 0 || static_cast<zip_uint64_t>(bytes_read) != st.size) {
            RAISE(ErrorCode::io, "failed to read file from zip: %s (expected %zu bytes, got %zd bytes)", name.c_str(), st.size, bytes_read);
        }

        insert_path(root, name, std::move(buffer), false);
        file_count++;
    }

    //print_tree(root.get());
    log_verbose("Zipper::extract_to_memory: %s (files: %d)", zip_path.c_str(), file_count);

    SUCCEED();
}

} // namespace orion
