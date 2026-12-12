#include "redshell/riivolution.h"

#ifdef _WIN32
#include <windows.h>
#endif

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <map>
#include <memory>
#include <stdexcept>
#include <system_error>

namespace fs = std::filesystem;

namespace redshell {
namespace {

std::string lower(std::string_view text) {
    std::string out(text);
    std::ranges::transform(out, out.begin(), [](unsigned char c) { return std::tolower(c); });
    return out;
}

bool equal_ignore_case(std::string_view a, std::string_view b) { return lower(a) == lower(b); }

std::string_view trim(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
    return s;
}

// ---------------------------------------------------------------- XML

// An element with its attributes and child elements; Riivolution files keep everything
// in attributes, so text content is ignored.
struct Element {
    std::string name;
    std::vector<std::pair<std::string, std::string>> attributes;
    std::vector<Element> children;

    const std::string* attr(std::string_view key) const {
        for (const auto& [name, value] : attributes) {
            if (name == key) return &value;
        }
        return nullptr;
    }
    std::string attr_or(std::string_view key, std::string_view fallback) const {
        const std::string* value = attr(key);
        return value ? *value : std::string(fallback);
    }
    bool flag(std::string_view key, bool fallback) const {
        const std::string* value = attr(key);
        return value ? (equal_ignore_case(*value, "true") || *value == "1") : fallback;
    }
};

[[noreturn]] void xml_error(const std::string& message) { throw std::runtime_error("Riivolution XML: " + message); }

std::string unescape(std::string_view text) {
    std::string out;
    for (size_t i = 0; i < text.size(); ++i) {
        static constexpr std::pair<std::string_view, char> kEntities[] = {
            {"&lt;", '<'}, {"&gt;", '>'}, {"&quot;", '"'}, {"&apos;", '\''}, {"&amp;", '&'}};
        bool replaced = false;
        for (const auto& [entity, c] : kEntities) {
            if (text.substr(i, entity.size()) == entity) {
                out.push_back(c);
                i += entity.size() - 1;
                replaced = true;
                break;
            }
        }
        if (!replaced) out.push_back(text[i]);
    }
    return out;
}

Element parse_xml(std::string_view text) {
    std::vector<Element> stack(1);
    size_t at = 0;
    while ((at = text.find('<', at)) != std::string_view::npos) {
        const std::string_view rest = text.substr(at);
        if (rest.starts_with("<!--") || rest.starts_with("<?") || rest.starts_with("<!")) {
            const std::string_view close = rest.starts_with("<!--") ? "-->" : ">";
            const size_t end = rest.find(close);
            if (end == std::string_view::npos) xml_error("unterminated comment or declaration");
            at += end + close.size();
            continue;
        }
        // The tag ends at the first '>' outside a quoted attribute value.
        size_t end = 1;
        for (char quote = 0; end < rest.size(); ++end) {
            const char c = rest[end];
            if (quote != 0) {
                if (c == quote) quote = 0;
            } else if (c == '"' || c == '\'') {
                quote = c;
            } else if (c == '>') {
                break;
            }
        }
        if (end >= rest.size()) xml_error("unterminated tag");
        std::string_view tag = rest.substr(1, end - 1);
        at += end + 1;
        if (tag.starts_with('/')) {
            if (stack.size() < 2) xml_error("unexpected </" + std::string(tag.substr(1)) + ">");
            Element element = std::move(stack.back());
            stack.pop_back();
            if (element.name != trim(tag.substr(1)))
                xml_error("<" + element.name + "> is closed by <" + std::string(tag) + ">");
            stack.back().children.push_back(std::move(element));
            continue;
        }
        const bool self_closing = tag.ends_with('/');
        if (self_closing) tag.remove_suffix(1);
        tag = trim(tag);
        size_t name_end = 0;
        while (name_end < tag.size() && !std::isspace(static_cast<unsigned char>(tag[name_end]))) ++name_end;
        Element element{std::string(tag.substr(0, name_end)), {}, {}};
        std::string_view attrs = trim(tag.substr(name_end));
        while (!attrs.empty()) {
            const size_t equals = attrs.find('=');
            if (equals == std::string_view::npos) xml_error("malformed attribute in <" + element.name + ">");
            const std::string key(trim(attrs.substr(0, equals)));
            std::string_view value = trim(attrs.substr(equals + 1));
            if (value.empty() || (value.front() != '"' && value.front() != '\'')) {
                xml_error("unquoted attribute in <" + element.name + ">");
            }
            const size_t close = value.find(value.front(), 1);
            if (close == std::string_view::npos) xml_error("unterminated attribute in <" + element.name + ">");
            element.attributes.emplace_back(key, unescape(value.substr(1, close - 1)));
            attrs = trim(value.substr(close + 1));
        }
        if (self_closing) {
            stack.back().children.push_back(std::move(element));
        } else {
            stack.push_back(std::move(element));
        }
    }
    if (stack.size() != 1) xml_error("<" + stack.back().name + "> is never closed");
    if (stack.front().children.empty()) xml_error("no root element");
    return std::move(stack.front().children.front());
}

// ---------------------------------------------------------------- options

std::vector<const Element*> options_of(const Element& root) {
    std::vector<const Element*> options;
    for (const Element& block : root.children) {
        if (block.name != "options") continue;
        for (const Element& section : block.children) {
            if (section.name != "section") continue;
            for (const Element& option : section.children) {
                if (option.name == "option") options.push_back(&option);
            }
        }
    }
    return options;
}

std::vector<std::string> active_patches(const Element& root, std::span<const RiivolutionChoice> requested) {
    const std::vector<const Element*> options = options_of(root);
    std::vector<RiivolutionChoice> choices(requested.begin(), requested.end());
    if (choices.empty()) {
        // Pulsar packs name the option that loads them "Pack"; enable its first choice.
        for (const Element* option : options) {
            if (!equal_ignore_case(option->attr_or("name", ""), "Pack")) continue;
            for (const Element& choice : option->children) {
                if (choice.name == "choice") {
                    choices.push_back({"Pack", choice.attr_or("name", "")});
                    break;
                }
            }
        }
    }
    for (const RiivolutionChoice& choice : choices) {
        const bool known = std::ranges::any_of(options, [&](const Element* option) {
            return equal_ignore_case(option->attr_or("name", ""), choice.option);
        });
        if (!known) xml_error("no option \"" + choice.option + "\"");
    }
    std::vector<std::string> ids;
    for (const Element* option : options) {
        std::vector<const Element*> list;
        for (const Element& child : option->children) {
            if (child.name == "choice") list.push_back(&child);
        }
        const Element* selected = nullptr;
        const auto requested_choice = std::ranges::find_if(choices, [&](const RiivolutionChoice& c) {
            return equal_ignore_case(c.option, option->attr_or("name", ""));
        });
        if (requested_choice != choices.end()) {
            if (!requested_choice->choice.empty()) {
                const auto it = std::ranges::find_if(list, [&](const Element* c) {
                    return equal_ignore_case(c->attr_or("name", ""), requested_choice->choice);
                });
                if (it == list.end()) {
                    xml_error("option \"" + requested_choice->option + "\" has no choice \"" +
                              requested_choice->choice + "\"");
                }
                selected = *it;
            }
        } else {
            const size_t index = std::strtoul(option->attr_or("default", "0").c_str(), nullptr, 10);
            if (index >= 1 && index <= list.size()) selected = list[index - 1];
        }
        if (selected == nullptr) continue;
        for (const Element& patch : selected->children) {
            if (patch.name == "patch" && patch.attr("id")) ids.push_back(*patch.attr("id"));
        }
    }
    return ids;
}

// ---------------------------------------------------------------- FST

uint32_t be32(std::span<const uint8_t> bytes, size_t at) {
    return (uint32_t{bytes[at]} << 24) | (uint32_t{bytes[at + 1]} << 16) | (uint32_t{bytes[at + 2]} << 8) |
           bytes[at + 3];
}

void put32(std::vector<uint8_t>& out, uint32_t value) {
    for (int shift = 24; shift >= 0; shift -= 8) out.push_back(static_cast<uint8_t>(value >> shift));
}

struct Node {
    std::string name;
    bool dir = false;
    uint32_t offset = 0;  // as stored: the disc offset divided by 4
    uint32_t size = 0;
    const fs::path* host = nullptr;  // replacement file
    std::vector<std::unique_ptr<Node>> children;

    Node* child(std::string_view wanted) const {
        for (const auto& c : children) {
            if (equal_ignore_case(c->name, wanted)) return c.get();
        }
        return nullptr;
    }
    // Inserts in case-insensitive name order, the order of the disc's own FST.
    Node* add(std::string child_name, bool is_dir) {
        auto node = std::make_unique<Node>();
        node->name = std::move(child_name);
        node->dir = is_dir;
        const auto at =
            std::ranges::find_if(children, [&](const auto& c) { return lower(c->name) > lower(node->name); });
        return children.insert(at, std::move(node))->get();
    }
};

// Reads the entries [first, end) of a directory; returns the index after them.
uint32_t read_children(std::span<const uint8_t> fst, uint32_t count, uint32_t first, uint32_t end, Node& parent) {
    const size_t strings = size_t{count} * 12;
    uint32_t i = first;
    while (i < end) {
        auto node = std::make_unique<Node>();
        const uint32_t word = be32(fst, i * 12);
        node->dir = (word >> 24) & 1;
        for (size_t at = strings + (word & 0x00FFFFFF); at < fst.size() && fst[at] != 0; ++at)
            node->name.push_back(fst[at]);
        node->offset = be32(fst, i * 12 + 4);
        node->size = be32(fst, i * 12 + 8);
        const uint32_t next = node->dir ? node->size : i + 1;
        if (next <= i || next > end)
            throw std::runtime_error("fst.bin: directory entry " + std::to_string(i) + " is invalid");
        if (node->dir) read_children(fst, count, i + 1, next, *node);
        parent.children.push_back(std::move(node));
        i = next;
    }
    return i;
}

struct Writer {
    std::vector<uint8_t> entries;
    std::string strings;
    uint32_t index = 0;

    void write(const Node& node, uint32_t parent) {
        const uint32_t self = index++;
        // The root has no name; the string table starts with its first child's.
        // Entries hold the name offset in 24 bits.
        if (strings.size() > 0x00FFFFFFu) throw std::runtime_error("the patched FST's name table is too large");
        const auto name_offset = static_cast<uint32_t>(strings.size());
        if (self != 0) {
            strings += node.name;
            strings.push_back('\0');
        }
        put32(entries, (node.dir ? 0x01000000u : 0u) | (self != 0 ? name_offset : 0u));
        if (!node.dir) {
            put32(entries, node.offset);
            put32(entries, node.size);
            return;
        }
        put32(entries, parent);
        const size_t next_at = entries.size();
        put32(entries, 0);  // patched below
        for (const auto& child : node.children) write(*child, self);
        for (int i = 0; i < 4; ++i) entries[next_at + i] = static_cast<uint8_t>(index >> (24 - 8 * i));
    }
};

// ---------------------------------------------------------------- rules

// The type of `path` itself: symlinks are never followed, so SD paths cannot lead
// outside the SD root through them.
fs::file_type type_of(const fs::path& path) {
#ifdef _WIN32
    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) return fs::file_type::not_found;
    if (attributes & FILE_ATTRIBUTE_REPARSE_POINT) return fs::file_type::symlink;
#endif
    std::error_code ec;
    return fs::symlink_status(path, ec).type();
}

bool is_file_or_dir(fs::file_type type) { return type == fs::file_type::regular || type == fs::file_type::directory; }

// A rule's SD path: the patch's `root` joined to its `external`.
std::string join_root(std::string_view root, std::string_view external) {
    const bool separated = root.empty() || external.empty() || root.ends_with('/') || external.starts_with('/');
    return std::string(root) + (separated ? "" : "/") + std::string(external);
}

std::optional<fs::path> resolve_external(const fs::path& root, std::string_view external) {
    fs::path path = root;
    size_t start = 0;
    while (start <= external.size()) {
        const size_t end = std::min(external.find('/', start), external.size());
        const std::string part(external.substr(start, end - start));
        start = end + 1;
        if (part.empty() || part == ".") continue;
        if (part == ".." || part.find('\\') != std::string::npos) return std::nullopt;
#ifdef _WIN32
        if (part.find(':') != std::string::npos || part.ends_with('.') || part.ends_with(' ')) return std::nullopt;
#endif
        if (is_file_or_dir(type_of(path / part))) {
            path /= part;
            continue;
        }
        std::optional<fs::path> match;
        std::error_code ec;
        for (fs::directory_iterator it(path, ec), stop; !ec && it != stop; it.increment(ec)) {
            if (is_file_or_dir(type_of(it->path())) && equal_ignore_case(it->path().filename().string(), part)) {
                match = it->path();
                break;
            }
        }
        if (!match) return std::nullopt;
        path = *match;
    }
    return path;
}

std::vector<std::string> split(std::string_view path) {
    std::vector<std::string> parts;
    size_t start = 0;
    while (start <= path.size()) {
        const size_t end = std::min(path.find('/', start), path.size());
        if (end > start) parts.emplace_back(path.substr(start, end - start));
        start = end + 1;
    }
    return parts;
}

// The regular files and directories in `dir` (no symlinks, no names with a `\`), sorted so
// the merged FST does not depend on directory iteration order.
std::vector<fs::directory_entry> sorted_entries(const fs::path& dir) {
    std::vector<fs::directory_entry> entries;
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), stop; !ec && it != stop; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (is_file_or_dir(type_of(it->path())) && name.find('\\') == std::string::npos) entries.push_back(*it);
    }
    std::ranges::sort(entries, [](const auto& a, const auto& b) { return a.path().filename() < b.path().filename(); });
    return entries;
}

class Patcher {
public:
    Patcher(std::span<const uint8_t> fst, fs::path sd_root) : sd_root_(std::move(sd_root)) {
        if (fst.size() < 12 || (fst[0] & 1) == 0)
            throw std::runtime_error("fst.bin does not start with a root directory");
        const uint32_t count = be32(fst, 8);
        if (count == 0 || size_t{count} * 12 > fst.size())
            throw std::runtime_error("fst.bin entry count is out of range");
        root_.dir = true;
        read_children(fst, count, 1, count, root_);
        disc_end_ = 0;
        visit(root_, [&](const Node& node, const std::string&) {
            if (!node.dir) disc_end_ = std::max(disc_end_, uint64_t{node.offset} * 4 + node.size);
        });
    }

    void apply(const Element& patch) {
        const std::string root = patch.attr_or("root", "");
        auto external = [&](const Element& rule) { return join_root(root, rule.attr_or("external", "")); };
        for (const Element& rule : patch.children) {
            if (rule.name == "savegame") {
                notes_.push_back("savegame redirect is not applied; pass a separate --nand-dir to isolate saves");
            } else if (rule.name == "file") {
                if (rule.attr("offset")) {
                    notes_.push_back("partial file patch of " + rule.attr_or("disc", "?") + " is not supported");
                    continue;
                }
                const auto host = resolve_external(sd_root_, external(rule));
                if (!host || type_of(*host) != fs::file_type::regular) {
                    notes_.push_back("missing external file " + external(rule));
                    continue;
                }
                replace(rule.attr_or("disc", ""), *host, rule.flag("create", false));
            } else if (rule.name == "folder") {
                const auto host = resolve_external(sd_root_, external(rule));
                if (!host || type_of(*host) != fs::file_type::directory) {
                    notes_.push_back("missing external folder " + external(rule));
                    continue;
                }
                const bool recursive = rule.flag("recursive", true);
                if (const std::string* disc = rule.attr("disc")) {
                    folder(*host, *disc, rule.flag("create", false), recursive);
                } else {
                    by_name(*host, recursive);
                }
            }
        }
    }

    RiivolutionDisc finish() {
        RiivolutionDisc disc;
        // Replaced and added files get distinct 32 KiB-aligned offsets past the disc's end.
        uint64_t cursor = disc_end_;
        visit(root_, [&](Node& node, const std::string& path) {
            if (node.dir || node.host == nullptr) return;
            cursor = (cursor + 0x7FFF) & ~uint64_t{0x7FFF};
            node.offset = static_cast<uint32_t>(cursor >> 2);
            std::error_code ec;
            const uint64_t size = fs::file_size(*node.host, ec);
            if (ec || size > UINT32_MAX) throw std::runtime_error("cannot read " + node.host->string());
            node.size = static_cast<uint32_t>(size);
            // An empty file still takes a slot, so it never shares a start with the next one
            // (the DVD model finds files by start and length).
            cursor += std::max<uint64_t>(size, 1);
            disc.files.emplace_back(path, *node.host);
        });
        if (cursor >> 2 > UINT32_MAX) throw std::runtime_error("the patched disc is larger than an FST can address");
        Writer writer;
        writer.write(root_, 0);
        disc.fst = std::move(writer.entries);
        disc.fst.insert(disc.fst.end(), writer.strings.begin(), writer.strings.end());
        disc.notes = std::move(notes_);
        disc.replaced = replaced_;
        disc.added = added_;
        return disc;
    }

private:
    // Calls f(node, path) for every entry below `node`, in FST order.
    template <typename F>
    static void visit(Node& node, F&& f, const std::string& path = "") {
        for (const auto& child : node.children) {
            const std::string child_path = path + "/" + child->name;
            f(*child, child_path);
            if (child->dir) visit(*child, f, child_path);
        }
    }

    const fs::path* keep(const fs::path& host) { return hosts_.emplace_back(std::make_unique<fs::path>(host)).get(); }

    // The directory at `parts`, created if `create` is set; nullptr if it does not exist
    // or a file is in the way.
    Node* directory(std::span<const std::string> parts, bool create) {
        Node* node = &root_;
        for (const std::string& part : parts) {
            Node* next = node->child(part);
            if (next != nullptr && !next->dir) return nullptr;
            if (next == nullptr) {
                if (!create) return nullptr;
                next = node->add(part, true);
            }
            node = next;
        }
        return node;
    }

    void replace(std::string_view disc_path, const fs::path& host, bool create) {
        const std::vector<std::string> parts = split(disc_path);
        if (parts.empty()) return;
        Node* node = directory(std::span(parts).first(parts.size() - 1), create);
        if (node == nullptr) return;
        Node* file = node->child(parts.back());
        if (file != nullptr && file->dir) return;
        if (file == nullptr) {
            if (!create) return;
            file = node->add(parts.back(), false);
            ++added_;
        } else if (file->host == nullptr) {
            ++replaced_;
        }
        file->host = keep(host);
    }

    void folder(const fs::path& host, const std::string& disc, bool create, bool recursive) {
        const std::string base = disc.ends_with('/') ? disc.substr(0, disc.size() - 1) : disc;
        // The disc directory exists even if the external one is empty (Pulsar lists /patches).
        if (create) directory(split(base), true);
        for (const fs::directory_entry& entry : sorted_entries(host)) {
            const std::string name = entry.path().filename().string();
            const fs::file_type type = type_of(entry.path());
            if (type == fs::file_type::regular) {
                replace(base + "/" + name, entry.path(), create);
            } else if (recursive && type == fs::file_type::directory) {
                folder(entry.path(), base + "/" + name, create, recursive);
            }
        }
    }

    // A folder without a disc path replaces disc files of the same name anywhere.
    void by_name(const fs::path& host, bool recursive) {
        for (const fs::directory_entry& entry : sorted_entries(host)) {
            const fs::file_type type = type_of(entry.path());
            if (recursive && type == fs::file_type::directory) {
                by_name(entry.path(), recursive);
                continue;
            }
            if (type != fs::file_type::regular) continue;
            const std::string name = entry.path().filename().string();
            std::vector<std::string> matches;
            visit(root_, [&](const Node& node, const std::string& path) {
                if (!node.dir && equal_ignore_case(node.name, name)) matches.push_back(path);
            });
            for (const std::string& path : matches) replace(path, entry.path(), false);
        }
    }

    fs::path sd_root_;
    Node root_;
    uint64_t disc_end_ = 0;
    std::vector<std::unique_ptr<fs::path>> hosts_;
    std::vector<std::string> notes_;
    size_t replaced_ = 0;
    size_t added_ = 0;
};

}  // namespace

std::optional<RiivolutionChoice> parse_riivolution_choice(std::string_view text) {
    const size_t equals = text.find('=');
    if (equals == std::string_view::npos) return std::nullopt;
    const std::string_view option = trim(text.substr(0, equals));
    if (option.empty()) return std::nullopt;
    return RiivolutionChoice{std::string(option), std::string(trim(text.substr(equals + 1)))};
}

fs::path default_riivolution_root(const fs::path& xml) { return fs::absolute(xml).parent_path().parent_path(); }

RiivolutionDisc apply_riivolution(const fs::path& xml, const fs::path& sd_root,
                                  std::span<const RiivolutionChoice> choices, std::span<const uint8_t> fst) {
    std::ifstream file(xml, std::ios::binary);
    if (!file) throw std::runtime_error("cannot open " + xml.string());
    const std::string text{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    const Element root = parse_xml(text);
    Patcher patcher(fst, sd_root);
    for (const std::string& id : active_patches(root, choices)) {
        const auto patch = std::ranges::find_if(
            root.children, [&](const Element& e) { return e.name == "patch" && e.attr("id") && *e.attr("id") == id; });
        if (patch == root.children.end()) xml_error("patch \"" + id + "\" is not defined");
        patcher.apply(*patch);
    }
    return patcher.finish();
}

}  // namespace redshell
