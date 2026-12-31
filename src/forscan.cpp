// forscan - a dependency-free Fortran interface and variable scanner.
//
// This program is intentionally self-contained.  It reads Fortran source
// files from a local directory and writes local Markdown/JSON reports.  It
// contains no network code, no telemetry, and no third-party components.
//
// Build: Visual Studio 2017 (v141) or any C++11 compiler.  See README.md.

#if defined(_MSC_VER) && !defined(_CRT_SECURE_NO_WARNINGS)
#define _CRT_SECURE_NO_WARNINGS
#endif

#include <algorithm>
#include <cerrno>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#endif

namespace forscan {

static const char* kVersion = "1.4.1";
static const int kMaxIncludeDepth = 32;
static const int kMaxInitText = 160;

// ---------------------------------------------------------------------------
// Small string helpers
// ---------------------------------------------------------------------------

static std::string lowerAscii(const std::string& s) {
    std::string r = s;
    for (size_t i = 0; i < r.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(r[i]);
        if (c >= 'A' && c <= 'Z') r[i] = static_cast<char>(c - 'A' + 'a');
    }
    return r;
}

static bool startsWith(const std::string& s, const std::string& prefix) {
    return s.size() >= prefix.size() && s.compare(0, prefix.size(), prefix) == 0;
}

static bool endsWith(const std::string& s, const std::string& suffix) {
    return s.size() >= suffix.size() &&
           s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

static std::string trim(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

static std::string normalizeDisplayPath(std::string s) {
    for (size_t i = 0; i < s.size(); ++i)
        if (s[i] == '\\') s[i] = '/';
    while (s.size() > 1 && s[s.size() - 1] == '/') s.pop_back();
    return s;
}

static std::string pathBaseName(const std::string& p) {
    size_t pos = p.find_last_of("/\\");
    return pos == std::string::npos ? p : p.substr(pos + 1);
}

static std::string pathDirName(const std::string& p) {
    size_t pos = p.find_last_of("/\\");
    if (pos == std::string::npos) return "";
    if (pos == 0) return p.substr(0, 1);
    return p.substr(0, pos);
}

static std::string pathExtension(const std::string& p) {
    std::string b = pathBaseName(p);
    size_t pos = b.find_last_of('.');
    if (pos == std::string::npos) return "";
    return lowerAscii(b.substr(pos));
}

static std::string joinPath(const std::string& a, const std::string& b) {
    if (a.empty()) return b;
    if (b.empty()) return a;
    char last = a[a.size() - 1];
    if (last == '/' || last == '\\') return a + b;
#ifdef _WIN32
    return a + "\\" + b;
#else
    return a + "/" + b;
#endif
}

static bool hasDrivePrefix(const std::string& p) {
    return p.size() >= 2 && std::isalpha(static_cast<unsigned char>(p[0])) &&
           p[1] == ':';
}

static bool isAbsolutePath(const std::string& p) {
    if (p.empty()) return false;
    if (hasDrivePrefix(p)) return true;
    return p[0] == '/' || p[0] == '\\';
}

static std::string toNativeSeparators(std::string s) {
#ifdef _WIN32
    for (size_t i = 0; i < s.size(); ++i)
        if (s[i] == '/') s[i] = '\\';
#else
    for (size_t i = 0; i < s.size(); ++i)
        if (s[i] == '\\') s[i] = '/';
#endif
    return s;
}

static std::string relativeToRoot(const std::string& root,
                                  const std::string& path) {
    std::string r = normalizeDisplayPath(root);
    std::string p = normalizeDisplayPath(path);
    std::string rl = lowerAscii(r);
    std::string pl = lowerAscii(p);
    if (pl == rl) return ".";
    if (pl.size() > rl.size() && pl.compare(0, rl.size(), rl) == 0 &&
        p[normalizeDisplayPath(root).size()] == '/') {
        return p.substr(r.size() + 1);
    }
#ifdef _WIN32
    (void)rl;
#endif
    return p;
}

// ---------------------------------------------------------------------------
// File and directory access (Win32 wide APIs on Windows, POSIX elsewhere)
// ---------------------------------------------------------------------------

#ifdef _WIN32
static std::wstring utf8ToWide(const std::string& s) {
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()),
                                NULL, 0);
    if (n <= 0) return std::wstring();
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()),
                        &w[0], n);
    return w;
}

static std::string wideToUtf8(const std::wstring& w) {
    if (w.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                                NULL, 0, NULL, NULL);
    if (n <= 0) return std::string();
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                        &s[0], n, NULL, NULL);
    return s;
}
#endif

static bool readTextFile(const std::string& path, std::string& out,
                         std::string& err) {
    out.clear();
    FILE* f = NULL;
#ifdef _WIN32
    std::wstring wp = utf8ToWide(path);
    f = _wfopen(wp.c_str(), L"rb");
#else
    f = std::fopen(path.c_str(), "rb");
#endif
    if (!f) {
        err = "cannot open file";
        return false;
    }
    char buf[8192];
    size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) out.append(buf, n);
    if (std::ferror(f)) {
        err = "read error";
        std::fclose(f);
        return false;
    }
    std::fclose(f);
    // UTF-8 BOM.
    if (out.size() >= 3 && static_cast<unsigned char>(out[0]) == 0xEF &&
        static_cast<unsigned char>(out[1]) == 0xBB &&
        static_cast<unsigned char>(out[2]) == 0xBF) {
        out.erase(0, 3);
    }
    return true;
}

class OutFile {
public:
    OutFile() : f_(NULL) {}
    ~OutFile() { close(); }

    bool open(const std::string& path, bool bomencoded) {
        close();
#ifdef _WIN32
        std::wstring wp = utf8ToWide(path);
        f_ = _wfopen(wp.c_str(), L"wb");
#else
        f_ = std::fopen(path.c_str(), "wb");
#endif
        if (!f_) return false;
        if (bomencoded) {
            static const unsigned char bom[3] = {0xEF, 0xBB, 0xBF};
            std::fwrite(bom, 1, 3, f_);
        }
        return true;
    }

    void close() {
        if (f_) {
            std::fclose(f_);
            f_ = NULL;
        }
    }

    bool good() const { return f_ != NULL; }

    void write(const std::string& s) {
        if (f_ && !s.empty()) std::fwrite(s.data(), 1, s.size(), f_);
    }
    void line(const std::string& s = "") {
        write(s);
        write("\n");
    }

private:
    FILE* f_;
};

static bool removeFileQuiet(const std::string& path) {
    if (path.empty()) return true;
#ifdef _WIN32
    std::wstring wp = utf8ToWide(toNativeSeparators(path));
    if (DeleteFileW(wp.c_str())) return true;
    DWORD e = GetLastError();
    return e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND;
#else
    std::string p = toNativeSeparators(path);
    if (std::remove(p.c_str()) == 0) return true;
    return errno == ENOENT;
#endif
}

static bool markdownFenceOpen(const std::string& line, char& marker,
                              size_t& runLength) {
    std::string t = trim(line);
    if (t.size() < 3) return false;
    char c = t[0];
    if (c != '`' && c != '~') return false;
    size_t n = 0;
    while (n < t.size() && t[n] == c) ++n;
    if (n < 3) return false;
    marker = c;
    runLength = n;
    return true;
}

static bool markdownFenceClose(const std::string& line, char marker,
                               size_t minRunLength) {
    std::string t = trim(line);
    if (t.size() < minRunLength || t[0] != marker) return false;
    size_t n = 0;
    while (n < t.size() && t[n] == marker) ++n;
    if (n < minRunLength) return false;
    for (size_t i = n; i < t.size(); ++i) {
        if (!std::isspace(static_cast<unsigned char>(t[i]))) return false;
    }
    return true;
}

static bool markdownTableSeparator(const std::string& line) {
    std::string t = trim(line);
    if (t.size() < 3) return false;
    bool hasPipe = false;
    bool hasDash = false;
    for (size_t i = 0; i < t.size(); ++i) {
        char c = t[i];
        if (c == '|')
            hasPipe = true;
        else if (c == '-')
            hasDash = true;
        else if (c != ':' && c != ' ' && c != '\t')
            return false;
    }
    return hasPipe && hasDash;
}

static bool markdownTableStart(const std::vector<std::string>& lines,
                               size_t i, size_t end) {
    if (i + 1 >= end) return false;
    if (!startsWith(trim(lines[i]), "|")) return false;
    return markdownTableSeparator(lines[i + 1]);
}

static bool markdownHeadingLine(const std::string& line) {
    size_t n = 0;
    while (n < line.size() && line[n] == '#') ++n;
    return n >= 1 && n <= 6 && n < line.size() && line[n] == ' ';
}

class NumberedMarkdownWriter {
public:
    NumberedMarkdownWriter(const std::string& outputDir, size_t maxLines)
        : outputDir_(outputDir), maxLines_(maxLines), fileCount_(0),
          pendingActive_(false) {}

    bool addBlock(const std::vector<std::string>& block) {
        if (block.empty()) return true;
        if (block.size() > maxLines_) {
            error_ = "structural block is larger than the Markdown line limit";
            return false;
        }
        bool singleLine = block.size() == 1;
        if (singleLine && markdownHeadingLine(block[0])) {
            pending_.insert(pending_.end(), block.begin(), block.end());
            pendingActive_ = true;
            return true;
        }
        if (singleLine && pendingActive_ && trim(block[0]).empty()) {
            pending_.insert(pending_.end(), block.begin(), block.end());
            return true;
        }
        if (pendingActive_) {
            if (pending_.size() + block.size() > maxLines_) {
                error_ = "heading group is larger than the Markdown line limit";
                return false;
            }
            if (!current_.empty() &&
                current_.size() + pending_.size() + block.size() >
                    maxLines_) {
                if (!flush()) return false;
            }
            current_.insert(current_.end(), pending_.begin(),
                            pending_.end());
            pending_.clear();
            pendingActive_ = false;
        }
        if (!current_.empty() &&
            current_.size() + block.size() > maxLines_) {
            if (!flush()) return false;
        }
        current_.insert(current_.end(), block.begin(), block.end());
        return true;
    }

    bool finishChapter() {
        if (!pending_.empty()) {
            if (pending_.size() > maxLines_) {
                error_ = "heading group is larger than the Markdown line limit";
                return false;
            }
            if (!current_.empty() &&
                current_.size() + pending_.size() > maxLines_) {
                if (!flush()) return false;
            }
            current_.insert(current_.end(), pending_.begin(),
                            pending_.end());
            pending_.clear();
            pendingActive_ = false;
        }
        return flush();
    }
    size_t fileCount() const { return fileCount_; }
    const std::string& error() const { return error_; }

private:
    bool flush() {
        if (current_.empty()) return true;
        std::ostringstream os;
        os << std::setw(4) << std::setfill('0') << (fileCount_ + 1)
           << ".md";
        std::string name = os.str();
        std::string path = joinPath(outputDir_, name);
        OutFile file;
        if (!file.open(path, true)) {
            error_ = "cannot open numbered Markdown file: " + path;
            return false;
        }
        for (size_t i = 0; i < current_.size(); ++i)
            file.line(current_[i]);
        bool ok = file.good();
        file.close();
        if (!ok) {
            error_ = "failed while writing numbered Markdown file: " + path;
            return false;
        }
        ++fileCount_;
        current_.clear();
        return true;
    }

    std::string outputDir_;
    size_t maxLines_;
    size_t fileCount_;
    std::vector<std::string> current_;
    std::vector<std::string> pending_;
    bool pendingActive_;
    std::string error_;
};

static bool addMarkdownRange(const std::vector<std::string>& lines,
                             size_t begin, size_t end, size_t maxLines,
                             NumberedMarkdownWriter& writer) {
    if (maxLines < 8) return false;
    size_t blockLimit = maxLines - 2;
    size_t i = begin;
    while (i < end) {
        if (markdownTableStart(lines, i, end)) {
            size_t j = i + 2;
            while (j < end && startsWith(trim(lines[j]), "|")) ++j;
            size_t tableLines = j - i;
            if (tableLines <= blockLimit) {
                std::vector<std::string> block(lines.begin() + i,
                                               lines.begin() + j);
                if (!writer.addBlock(block)) return false;
            } else {
                size_t rowsPerPiece = blockLimit - 2;
                for (size_t row = i + 2; row < j; row += rowsPerPiece) {
                    size_t rowEnd = row + rowsPerPiece;
                    if (rowEnd > j) rowEnd = j;
                    std::vector<std::string> block;
                    block.push_back(lines[i]);
                    block.push_back(lines[i + 1]);
                    block.insert(block.end(), lines.begin() + row,
                                 lines.begin() + rowEnd);
                    if (!writer.addBlock(block)) return false;
                }
            }
            i = j;
            continue;
        }

        char marker = 0;
        size_t fenceLength = 0;
        if (markdownFenceOpen(lines[i], marker, fenceLength)) {
            size_t j = i + 1;
            bool closed = false;
            while (j < end) {
                if (markdownFenceClose(lines[j], marker, fenceLength)) {
                    closed = true;
                    ++j;
                    break;
                }
                ++j;
            }
            if (j - i <= blockLimit) {
                std::vector<std::string> block(lines.begin() + i,
                                               lines.begin() + j);
                if (!writer.addBlock(block)) return false;
            } else {
                size_t maxCodeLines = blockLimit - 2;
                size_t contentEnd = closed ? j - 1 : j;
                std::string closeLine =
                    closed ? lines[j - 1]
                           : std::string(fenceLength, marker);
                for (size_t p = i + 1; p < contentEnd;
                     p += maxCodeLines) {
                    size_t pieceEnd = p + maxCodeLines;
                    if (pieceEnd > contentEnd) pieceEnd = contentEnd;
                    std::vector<std::string> block;
                    block.push_back(lines[i]);
                    block.insert(block.end(), lines.begin() + p,
                                 lines.begin() + pieceEnd);
                    block.push_back(closeLine);
                    if (!writer.addBlock(block)) return false;
                }
            }
            i = j;
            continue;
        }

        std::vector<std::string> block(1, lines[i]);
        if (!writer.addBlock(block)) return false;
        ++i;
    }
    return writer.finishChapter();
}

static bool splitMarkdownReport(const std::string& sourcePath,
                                const std::string& outputDir, size_t maxLines,
                                size_t& fileCount, std::string& error) {
    fileCount = 0;
    error.clear();
    if (maxLines < 4) {
        error = "Markdown line limit is too small";
        return false;
    }
    std::string content;
    std::string readError;
    if (!readTextFile(sourcePath, content, readError)) {
        error = "cannot read generated Markdown: " + readError;
        return false;
    }
    std::vector<std::string> lines;
    {
        size_t start = 0;
        for (size_t i = 0; i < content.size(); ++i) {
            if (content[i] == '\n') {
                std::string line = content.substr(start, i - start);
                if (!line.empty() && line[line.size() - 1] == '\r')
                    line.erase(line.size() - 1);
                lines.push_back(line);
                start = i + 1;
            }
        }
        if (start < content.size()) {
            std::string line = content.substr(start);
            if (!line.empty() && line[line.size() - 1] == '\r')
                line.erase(line.size() - 1);
            lines.push_back(line);
        }
    }

    std::vector<size_t> h2Starts;
    bool inFence = false;
    char fenceMarker = 0;
    size_t fenceRunLength = 0;

    for (size_t i = 0; i < lines.size(); ++i) {
        if (inFence) {
            if (markdownFenceClose(lines[i], fenceMarker,
                                   fenceRunLength))
                inFence = false;
        } else {
            char marker = 0;
            size_t runLength = 0;
            if (markdownFenceOpen(lines[i], marker, runLength)) {
                inFence = true;
                fenceMarker = marker;
                fenceRunLength = runLength;
            } else if (startsWith(lines[i], "## ")) {
                h2Starts.push_back(i);
            }
        }
    }

    NumberedMarkdownWriter writer(outputDir, maxLines);
    if (h2Starts.empty()) {
        if (!addMarkdownRange(lines, 0, lines.size(), maxLines, writer)) {
            error = writer.error();
            if (error.empty()) error = "failed while splitting Markdown";
            return false;
        }
    } else {
        size_t firstEnd =
            h2Starts.size() > 1 ? h2Starts[1] : lines.size();
        if (!addMarkdownRange(lines, 0, firstEnd, maxLines, writer)) {
            error = writer.error();
            if (error.empty()) error = "failed while splitting Markdown";
            return false;
        }
        for (size_t k = 1; k < h2Starts.size(); ++k) {
            size_t begin = h2Starts[k];
            size_t end =
                k + 1 < h2Starts.size() ? h2Starts[k + 1] : lines.size();
            if (!addMarkdownRange(lines, begin, end, maxLines, writer)) {
                error = writer.error();
                if (error.empty()) error = "failed while splitting Markdown";
                return false;
            }
        }
    }
    fileCount = writer.fileCount();
    if (fileCount == 0) {
        error = "generated Markdown was empty";
        return false;
    }
    return true;
}

static bool fileExists(const std::string& path) {
#ifdef _WIN32
    std::wstring wp = utf8ToWide(toNativeSeparators(path));
    DWORD a = GetFileAttributesW(wp.c_str());
    return a != INVALID_FILE_ATTRIBUTES &&
           (a & FILE_ATTRIBUTE_DIRECTORY) == 0;
#else
    struct stat st;
    return stat(toNativeSeparators(path).c_str(), &st) == 0 &&
           S_ISREG(st.st_mode);
#endif
}

static bool dirExists(const std::string& path) {
#ifdef _WIN32
    std::wstring wp = utf8ToWide(toNativeSeparators(path));
    DWORD a = GetFileAttributesW(wp.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
#else
    struct stat st;
    return stat(toNativeSeparators(path).c_str(), &st) == 0 &&
           S_ISDIR(st.st_mode);
#endif
}

static bool makeDirectoryOne(const std::string& path) {
    if (path.empty() || dirExists(path)) return true;
#ifdef _WIN32
    std::wstring wp = utf8ToWide(toNativeSeparators(path));
    if (CreateDirectoryW(wp.c_str(), NULL)) return true;
    DWORD e = GetLastError();
    return e == ERROR_ALREADY_EXISTS && dirExists(path);
#else
    if (mkdir(toNativeSeparators(path).c_str(), 0777) == 0) return true;
    return errno == EEXIST && dirExists(path);
#endif
}

static bool makeDirectories(const std::string& path) {
    if (path.empty()) return false;
    std::string p = normalizeDisplayPath(path);
    if (p == "/" || p == ".") return true;
    std::string cur;
    size_t i = 0;
    if (hasDrivePrefix(p)) {
        cur = p.substr(0, 2);
        i = 2;
    } else if (!p.empty() && p[0] == '/') {
        cur = "/";
        i = 1;
    }
    while (i <= p.size()) {
        size_t j = p.find('/', i);
        if (j == std::string::npos) j = p.size();
        std::string part = p.substr(i, j - i);
        if (!part.empty()) {
            if (cur.empty()) cur = part;
            else if (cur == "/") cur += part;
            else cur += "/" + part;
            if (!makeDirectoryOne(cur)) return false;
        }
        if (j == p.size()) break;
        i = j + 1;
    }
    return true;
}

static void collectFilesRecursive(const std::string& root,
                                  std::vector<std::string>& files) {
#ifdef _WIN32
    std::wstring wroot = utf8ToWide(toNativeSeparators(root));
    std::wstring pattern = wroot;
    if (!pattern.empty() && pattern[pattern.size() - 1] != L'\\' &&
        pattern[pattern.size() - 1] != L'/')
        pattern += L"\\";
    pattern += L"*";
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    std::vector<std::string> dirs;
    do {
        std::wstring name = fd.cFileName;
        if (name == L"." || name == L"..") continue;
        std::wstring full = wroot;
        if (!full.empty() && full[full.size() - 1] != L'\\' &&
            full[full.size() - 1] != L'/')
            full += L"\\";
        full += name;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            // Avoid reparse-point loops (junctions/symlinks).
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
                dirs.push_back(wideToUtf8(full));
        } else {
            files.push_back(wideToUtf8(full));
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    for (size_t i = 0; i < dirs.size(); ++i)
        collectFilesRecursive(dirs[i], files);
#else
    DIR* d = opendir(root.c_str());
    if (!d) return;
    struct dirent* e = NULL;
    while ((e = readdir(d)) != NULL) {
        std::string name = e->d_name;
        if (name == "." || name == "..") continue;
        std::string full = joinPath(root, name);
        if (dirExists(full)) collectFilesRecursive(full, files);
        else if (fileExists(full)) files.push_back(full);
    }
    closedir(d);
#endif
}

static bool isSourceExtension(const std::string& ext) {
    return ext == ".f90" || ext == ".f95" || ext == ".f03" ||
           ext == ".f08" || ext == ".f" || ext == ".for" ||
           ext == ".ftn" || ext == ".f77" || ext == ".fpp";
}

static bool isIncludeExtension(const std::string& ext) {
    return ext == ".inc" || ext == ".h" || ext == ".hpp" ||
           ext == ".fh" || ext == ".finc";
}

static bool isFixedFormExtension(const std::string& ext) {
    return ext == ".f" || ext == ".for" || ext == ".ftn" ||
           ext == ".f77";
}

// ---------------------------------------------------------------------------
// Token and logical-statement model
// ---------------------------------------------------------------------------

struct Token {
    enum Kind { Ident, Number, String, Punct };
    Kind kind;
    std::string text;
    std::string lower;
    int line;
    Token() : kind(Punct), line(0) {}
};

struct Stmt {
    std::vector<Token> toks;
    int fileId;
    int line;
    int endLine;
    Stmt() : fileId(-1), line(0), endLine(0) {}
};

struct SourceFile {
    std::string path;
    std::string display;
    bool fixed;
    bool isEntry;
    bool isIncluded;
    bool parsed;
    std::vector<Stmt> stmts;
    std::vector<std::string> includePaths;
    SourceFile()
        : fixed(false), isEntry(false), isIncluded(false), parsed(false) {}
};

struct Diagnostic {
    std::string message;
    std::string file;
    int line;
    Diagnostic() : line(0) {}
    Diagnostic(const std::string& m, const std::string& f, int l)
        : message(m), file(f), line(l) {}
};

struct UseStmt {
    std::string moduleName;
    bool only;
    bool intrinsicModule;
    std::vector<std::pair<std::string, std::string> > items; // local, original
    int line;
    UseStmt() : only(false), intrinsicModule(false), line(0) {}
};

enum EntityKind { EntityVar, EntityProc };

struct Entity {
    EntityKind kind;
    int id;
    Entity() : kind(EntityVar), id(-1) {}
    Entity(EntityKind k, int i) : kind(k), id(i) {}
};

struct VarUse {
    int varId;
    int procId;
    int line;
    int access; // bit mask: 1 read, 2 write, 4 passed as argument
    std::string localName;
    VarUse() : varId(-1), procId(-1), line(0), access(0) {}
};

struct IoSite {
    std::string kind;
    int line;
    IoSite() : line(0) {}
    IoSite(const std::string& k, int l) : kind(k), line(l) {}
};

struct CallSite {
    std::string sourceName;
    std::string nameLower;
    bool functionStyle;
    int line;
    int argCount;
    int stmtIndex;
    int tokenOpen;
    int tokenClose;
    std::vector<int> targets;
    std::string status; // resolved, ambiguous, indirect, unresolved, intrinsic
    CallSite()
        : functionStyle(false), line(0), argCount(0), stmtIndex(-1),
          tokenOpen(-1), tokenClose(-1) {}
};

struct Variable {
    std::string name;
    std::string lower;
    std::string typeSpec;
    std::string dims;
    std::string attrs;
    std::string intent;
    std::string initText;
    bool hasInit;
    bool isPublic;
    bool isSave;
    bool isPointer;
    bool isAllocatable;
    bool isParameter;
    bool isCommon;
    std::string commonBlock;
    int explicitVisibility; // -1 unspecified, 0 private, 1 public
    int scopeKind;          // VarScope
    int ownerModule;
    int ownerProc;
    int fileId;
    int line;
    std::vector<VarUse> uses;
    Variable()
        : hasInit(false), isPublic(true), isSave(false), isPointer(false),
          isAllocatable(false), isParameter(false), isCommon(false),
          explicitVisibility(-1), scopeKind(0), ownerModule(-1),
          ownerProc(-1), fileId(-1), line(0) {}
};

enum VarScope {
    VarModule = 0,
    VarLocal,
    VarArg,
    VarResult,
    VarCommon,
    VarComponent
};

struct Component {
    std::string name;
    std::string typeSpec;
    std::string dims;
    std::string attrs;
    std::string intent;
    std::string initText;
    bool hasInit;
    int line;
    Component() : hasInit(false), line(0) {}
};

struct TypeDef {
    std::string name;
    std::string lower;
    int ownerModule;
    int ownerProc;
    int fileId;
    int line;
    bool isPublic;
    std::vector<Component> components;
    TypeDef()
        : ownerModule(-1), ownerProc(-1), fileId(-1), line(0),
          isPublic(true) {}
};

struct ModuleUnit {
    std::string name;
    std::string lower;
    int fileId;
    int line;
    bool defaultPrivate;
    std::set<std::string> publicNames;
    std::set<std::string> privateNames;
    std::vector<UseStmt> uses;
    std::vector<int> varIds;
    std::vector<int> procIds;
    std::vector<int> typeIds;
    ModuleUnit() : fileId(-1), line(0), defaultPrivate(false) {}
};

enum ProcKind { ProcProgram, ProcSubroutine, ProcFunction };

struct Procedure {
    int id;
    ProcKind kind;
    std::string name;
    std::string lower;
    std::string signature;
    std::string returnType;
    std::string resultName;
    int fileId;
    int line;
    int endLine;
    int parentProc;
    int hostModule;
    bool isPublic;
    bool isInterface;
    bool isGeneric;
    bool recursive;
    bool pure;
    bool elemental;
    std::vector<std::string> argNames;
    std::vector<int> argIds;
    std::vector<int> varIds;
    int resultVarId;
    std::vector<int> childProcIds;
    std::vector<std::string> genericTargetNames;
    std::vector<int> genericTargetIds;
    std::vector<UseStmt> uses;
    std::vector<Stmt> stmts;
    std::vector<CallSite> calls;
    std::vector<VarUse> varUses;
    std::vector<IoSite> ioSites;
    bool reachable;
    int reachDepth;
    Procedure()
        : id(-1), kind(ProcSubroutine), fileId(-1), line(0), endLine(0),
          parentProc(-1), hostModule(-1), isPublic(true), isInterface(false),
          isGeneric(false), recursive(false), pure(false), elemental(false),
          resultVarId(-1),
          reachable(false), reachDepth(-1) {}
};

struct ScopeNames {
    std::map<std::string, Entity> vars;
    std::map<std::string, Entity> procs;
};

struct Options {
    std::string inputDir;
    std::string outputDir;
    std::string entry;
    std::vector<std::string> includeDirs;
    size_t maxMdLines;
    Options() : maxMdLines(10000) {}
};

// ---------------------------------------------------------------------------
// Console progress bars (ASCII, works in the Windows 7 console)
// ---------------------------------------------------------------------------

static bool progressConsole() {
#ifdef _WIN32
    HANDLE h = GetStdHandle(STD_ERROR_HANDLE);
    DWORD mode = 0;
    return h != INVALID_HANDLE_VALUE && h != NULL &&
           GetConsoleMode(h, &mode) != 0;
#else
    return isatty(STDERR_FILENO) != 0;
#endif
}

class ProgressBar {
public:
    ProgressBar()
        : animated_(progressConsole()), active_(false), phase_(0), phases_(0),
          total_(0), current_(0), lastLen_(0) {}

    void begin(int phase, int phases, const std::string& name, size_t total,
               const std::string& unit) {
        phase_ = phase;
        phases_ = phases;
        name_ = name;
        total_ = total;
        current_ = 0;
        unit_ = unit;
        active_ = true;
        lastLen_ = 0;
        if (!animated_)
            std::cerr << "[" << phase_ << "/" << phases_ << "] " << name_
                      << " ...";
        else
            draw();
        std::cerr.flush();
    }

    void update(size_t current) {
        if (!active_) return;
        if (current > total_) current = total_;
        current_ = current;
        if (animated_) draw();
    }

    void advance(size_t delta) {
        if (!active_) return;
        update(current_ + delta);
    }

    void finish(const std::string& detail = std::string()) {
        if (!active_) return;
        if (!animated_) {
            std::cerr << " done";
            if (!detail.empty()) std::cerr << " (" << detail << ")";
            std::cerr << "\n";
        } else {
            current_ = total_;
            draw();
            std::cerr << "\n";
        }
        active_ = false;
        lastLen_ = 0;
        std::cerr.flush();
    }

    void fail(const std::string& detail = std::string()) {
        if (!active_) return;
        if (!animated_) {
            std::cerr << " FAILED";
            if (!detail.empty()) std::cerr << " (" << detail << ")";
            std::cerr << "\n";
        } else {
            draw();
            std::cerr << "\n";
            if (!detail.empty()) std::cerr << "  ! " << detail << "\n";
        }
        active_ = false;
        lastLen_ = 0;
        std::cerr.flush();
    }

private:
    void draw() {
        const int barWidth = 24;
        std::ostringstream os;
        std::string label = name_;
        if (label.size() > 12) label = label.substr(0, 12);
        os << "[" << phase_ << "/" << phases_ << "] ";
        os << std::left << std::setw(12) << label << std::right;
        os << " [";
        int pct = 0;
        if (total_ > 0)
            pct = static_cast<int>((current_ * 100) / total_);
        if (pct > 100) pct = 100;
        int filled = (pct * barWidth) / 100;
        for (int i = 0; i < barWidth; ++i)
            os << (i < filled ? '#' : '.');
        os << "] " << std::setw(3) << pct << "%";
        if (unit_ != "%")
            os << " " << current_ << "/" << total_ << " " << unit_;
        std::string line = os.str();
        if (line.size() < lastLen_)
            line.append(lastLen_ - line.size(), ' ');
        std::cerr << '\r' << line << std::flush;
        lastLen_ = line.size();
    }

    bool animated_;
    bool active_;
    int phase_;
    int phases_;
    size_t total_;
    size_t current_;
    size_t lastLen_;
    std::string name_;
    std::string unit_;
};

// ---------------------------------------------------------------------------
// Project model and scanner
// ---------------------------------------------------------------------------

class Scanner {
public:
    Options opt;
    std::vector<SourceFile> files;
    std::vector<ModuleUnit> modules;
    std::vector<Procedure> procs;
    std::vector<Variable> vars;
    std::vector<TypeDef> types;
    std::vector<Diagnostic> diagnostics;
    std::map<std::string, int> fileIndex;
    std::map<std::string, int> moduleIndex;
    int entryFileId;
    int entryProcId;
    int countResolvedCalls;
    int countUnresolvedCalls;
    int countInterfacesSkipped;
    int countPreprocessorLines;
    int countAmbiguousCalls;
    int countIndirectCalls;
    int countIntrinsicCalls;
    size_t markdownFileCount;
    ProgressBar progress;

    Scanner()
        : entryFileId(-1), entryProcId(-1), countResolvedCalls(0),
          countUnresolvedCalls(0), countInterfacesSkipped(0),
          countPreprocessorLines(0), countAmbiguousCalls(0),
          countIndirectCalls(0), countIntrinsicCalls(0),
          markdownFileCount(0) {}

    bool run();

private:
    std::map<int, ScopeNames> moduleAllCache;
    std::map<int, ScopeNames> modulePublicCache;
    std::set<int> moduleAllBuilding;
    std::map<int, ScopeNames> procScopeCache;
    std::set<int> procScopeBuilding;
    std::map<std::string, std::vector<int> > globalProcIndex;
    std::map<int, std::vector<int> > callers;

    // Files and tokens
    int addFile(const std::string& path, int fixedOverride, bool entry);
    std::string fileKey(const std::string& path) const;
    void diag(const std::string& msg, int fileId, int line);
    bool ensureLoaded(int fileId);
    bool buildStatements(int fileId);
    bool resolveIncludePath(const std::string& fromFile,
                            const std::string& includeName,
                            std::string& outPath);
    void prescanIncludes(int fileId, std::set<int>& stack);
    std::vector<Stmt> expandFile(int fileId, std::set<int>& stack);
    bool includeInfo(const Stmt& st, std::string& includeName) const;
    void tokenize(const std::string& text, int fileId, int line,
                  std::vector<Token>& out) const;
    void addLogicalStatement(const std::string& text, int fileId, int startLine,
                             int endLine, std::vector<Stmt>& out) const;
    void splitSemicolons(const std::string& text,
                         std::vector<std::string>& parts) const;
    std::string removeComment(const std::string& line, char& quote) const;

    // Parsing helpers
    int coreStart(const Stmt& st) const;
    std::string tokenText(const Stmt& st, int i) const;
    bool isKeyword(const Stmt& st, int i, const char* k) const;
    bool isEndOfUnit(const Stmt& st, const std::string& what,
                     std::string* found) const;
    bool isUnitStart(const Stmt& st, ProcKind& kind, int& keywordPos,
                     std::string& name, std::vector<std::string>& args,
                     std::string& resultName, std::string& signature,
                     std::string& returnType, bool& recursive, bool& pure,
                     bool& elemental) const;
    bool looksLikeProcedureStart(const Stmt& st) const;
    bool isModuleDefinition(const Stmt& st) const;
    std::string tokensToSource(const std::vector<Token>& t, size_t a,
                               size_t b) const;
    std::string joinTokens(const std::vector<Token>& t, size_t a,
                           size_t b) const;
    int findMatchingParen(const std::vector<Token>& t, int open) const;
    void splitTopLevel(const std::vector<Token>& t, int a, int b,
                       std::vector<std::pair<int, int> >& parts) const;
    bool isTypeSpecKeyword(const std::string& k) const;
    bool isDeclarationKeyword(const std::string& k) const;
    bool isAttrKeyword(const std::string& k) const;
    bool isIoKeyword(const std::string& k) const;
    bool isIntrinsicSubroutine(const std::string& k) const;
    bool isIntrinsicModuleName(const std::string& k) const;

    // Top-level and unit parsing
    void parseTopLevel(std::vector<Stmt>& stmts);
    void parseModule(std::vector<Stmt>& stmts, size_t& i);
    void parseProgram(std::vector<Stmt>& stmts, size_t& i);
    void parseProcedure(std::vector<Stmt>& stmts, size_t& i, int hostModule,
                        int parentProc, bool isInterface);
    void parseProcedureBody(std::vector<Stmt>& stmts, size_t& i, int procId,
                            const std::string& endKind, bool isInterface);
    void parseDerivedType(std::vector<Stmt>& stmts, size_t& i,
                          int ownerModule, int ownerProc);
    void skipInterfaceBlock(std::vector<Stmt>& stmts, size_t& i, int fileId,
                            int line);
    void parseInterfaceBlock(std::vector<Stmt>& stmts, size_t& i,
                             int ownerModule, int ownerProc);
    void resolveGenericInterfaces();
    bool moduleHasPublicType(int moduleId, const std::string& lower) const;
    void parseUse(const Stmt& st, std::vector<UseStmt>& out, int fileId);
    void parseVisibility(const Stmt& st, ModuleUnit& mod);
    void parseDeclaration(const Stmt& st, int ownerModule, int ownerProc);
    bool parseTypeSpec(const std::vector<Token>& t, int start,
                       int& after, std::string& typeSpec) const;
    void parseAttributeList(const std::vector<Token>& t, int a, int b,
                            std::string& attrs, std::string& intent,
                            bool& isSave, bool& isPointer,
                            bool& isAllocatable, bool& isParameter,
                            int& explicitVisibility,
                            std::string& baseDims) const;
    void parseEntityList(const std::vector<Token>& t, int a, int b,
                         const std::string& typeSpec,
                         const std::string& attrs, const std::string& intent,
                         const std::string& baseDims, bool isSave,
                         bool isPointer, bool isAllocatable, bool isParameter,
                         int explicitVisibility, int ownerModule, int ownerProc,
                         int fileId, int line);
    void parseAttrOnlyStatement(const Stmt& st, int ownerModule, int ownerProc);
    void parseCommonStatement(const Stmt& st, int ownerModule, int ownerProc,
                              int fileId, int line);
    void parseSaveStatement(const Stmt& st, int ownerModule, int ownerProc);
    void parseComponentStatement(const Stmt& st, TypeDef& td, int fileId);
    void finalizeProcedureData(int procId);
    void finalizeProcedure(int procId);
    int findVarInScope(int ownerModule, int ownerProc,
                       const std::string& lower) const;
    int createVariable(const Variable& v, int ownerModule, int ownerProc);
    int createPlaceholderVariable(const std::string& name,
                                  const std::string& typeSpec, int scopeKind,
                                  int ownerModule, int ownerProc, int fileId,
                                  int line);
    Procedure* procPtr(int id);
    const Procedure* procPtr(int id) const;
    ModuleUnit* modulePtr(int id);
    const ModuleUnit* modulePtr(int id) const;
    const Variable* varPtr(int id) const;
    Variable* varPtr(int id);
    std::string varDisplay(int varId) const;
    std::string procDisplay(int procId) const;
    std::string typeDisplay(int typeId) const;
    std::string location(int fileId, int line) const;
    std::string siteList(int varId, int accessMask, bool reachableOnly,
                         size_t maxItems) const;
    std::string groupedSiteList(const std::vector<int>& varIds,
                                int accessMask, bool reachableOnly,
                                size_t maxItems) const;
    bool isUnitTerminator(const Stmt& st, const std::string& kind) const;
    bool isInterfaceStart(const Stmt& st) const;
    bool isTypeDefinitionStart(const Stmt& st) const;

    bool moduleEntityVisible(const ModuleUnit& mod,
                             const std::string& name) const;
    void finalizeModuleVisibility();
    const ScopeNames& moduleAll(int moduleId);
    const ScopeNames& modulePublic(int moduleId);
    const ScopeNames& procScope(int procId);
    void addUseImportsToScope(const std::vector<UseStmt>& uses,
                              ScopeNames& scope, const std::string& where,
                              int lineHint);
    int lookupProcedure(int procId, const std::string& name,
                        std::vector<int>& candidates, bool& indirect);
    void resolveCallsAndVariables();
    void analyzeProcedure(int procId);
    void collectCalls(const Stmt& st, Procedure& p, int stmtIndex);
    void collectVariableUses(const Stmt& st, Procedure& p, int stmtIndex,
                             const std::vector<CallSite>& callSites);
    int firstTopLevelAssignment(const std::vector<Token>& t, int start) const;
    int argCountAt(const std::vector<Token>& t, int open) const;
    int assignmentActionStart(const Stmt& st) const;
    bool acceptsArguments(int procId, int actual) const;
    void computeReachability();
    void buildCallerIndex();
    void writeMdHeader(OutFile& md);
    void writeMdCallTree(OutFile& md);
    void writeCallTreeRec(OutFile& md, int procId, int depth,
                          std::set<int>& expanded, const std::string& edge);
    void writeMdModules(OutFile& md);
    void writeMdTypes(OutFile& md);
    void writeMdProcedures(OutFile& md);
    void writeMdProcedure(OutFile& md, int procId);
    void writeMdVariables(OutFile& md);
    void writeMdCheckpoint(OutFile& md);
    void writeMdDiagnostics(OutFile& md);
    std::string useText(const UseStmt& u) const;
    bool isPersistentCandidate(int varId) const;
    bool writeJsonReport(const std::string& path);

public:
    bool generateReports();
};

// ---------------------------------------------------------------------------
// File handling and lexical preprocessing
// ---------------------------------------------------------------------------

void Scanner::diag(const std::string& msg, int fileId, int line) {
    std::string f = (fileId >= 0 && fileId < static_cast<int>(files.size()))
                        ? files[fileId].display
                        : std::string();
    diagnostics.push_back(Diagnostic(msg, f, line));
}

std::string Scanner::fileKey(const std::string& path) const {
    std::string k = normalizeDisplayPath(path);
#ifdef _WIN32
    k = lowerAscii(k);
#endif
    return k;
}

int Scanner::addFile(const std::string& path, int fixedOverride, bool entry) {
    std::string p = normalizeDisplayPath(path);
    std::string key = fileKey(p);
    std::map<std::string, int>::const_iterator it = fileIndex.find(key);
    if (it != fileIndex.end()) {
        int id = it->second;
        if (entry) files[id].isEntry = true;
        if (fixedOverride >= 0) files[id].fixed = (fixedOverride != 0);
        return id;
    }
    SourceFile f;
    f.path = p;
    f.display = p;
    if (fixedOverride >= 0) {
        f.fixed = (fixedOverride != 0);
    } else {
        std::string ext = pathExtension(p);
        f.fixed = isFixedFormExtension(ext);
    }
    f.isEntry = entry;
    int id = static_cast<int>(files.size());
    files.push_back(f);
    fileIndex[key] = id;
    return id;
}

std::string Scanner::removeComment(const std::string& line, char& quote) const {
    std::string out;
    out.reserve(line.size());
    for (size_t i = 0; i < line.size(); ++i) {
        char c = line[i];
        if (quote != 0) {
            out.push_back(c);
            if (c == quote) {
                if (i + 1 < line.size() && line[i + 1] == quote) {
                    out.push_back(line[++i]);
                } else {
                    quote = 0;
                }
            }
        } else {
            if (c == '\'' || c == '"') {
                quote = c;
                out.push_back(c);
            } else if (c == '!') {
                break;
            } else {
                out.push_back(c);
            }
        }
    }
    return out;
}

void Scanner::splitSemicolons(const std::string& text,
                              std::vector<std::string>& parts) const {
    std::string cur;
    char quote = 0;
    for (size_t i = 0; i < text.size(); ++i) {
        char c = text[i];
        if (quote != 0) {
            cur.push_back(c);
            if (c == quote) {
                if (i + 1 < text.size() && text[i + 1] == quote) {
                    cur.push_back(text[++i]);
                } else {
                    quote = 0;
                }
            }
        } else if (c == '\'' || c == '"') {
            quote = c;
            cur.push_back(c);
        } else if (c == ';') {
            if (!trim(cur).empty()) parts.push_back(trim(cur));
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    if (!trim(cur).empty()) parts.push_back(trim(cur));
}

void Scanner::tokenize(const std::string& text, int fileId, int line,
                       std::vector<Token>& out) const {
    (void)fileId;
    size_t i = 0;
    while (i < text.size()) {
        unsigned char c = static_cast<unsigned char>(text[i]);
        if (std::isspace(c)) {
            ++i;
            continue;
        }
        if (c == '!' ) {
            break;
        }
        if (std::isalpha(c) || c == '_') {
            size_t b = i++;
            while (i < text.size()) {
                unsigned char d = static_cast<unsigned char>(text[i]);
                if (std::isalnum(d) || d == '_' || d == '$') ++i;
                else break;
            }
            Token t;
            t.kind = Token::Ident;
            t.text = text.substr(b, i - b);
            t.lower = lowerAscii(t.text);
            t.line = line;
            // Fortran permits the END of a program unit to be written
            // without a separating blank: endsubroutine, endfunction,
            // endmodule, endprogram, endif, enddo, ... .  Split only the
            // known block/unit keywords; "endfile" is an I/O statement, not
            // an END keyword followed by FILE.
            if (t.lower.size() > 3 && startsWith(t.lower, "end")) {
                std::string suffix = t.lower.substr(3);
                static const char* endSuffixes[] = {
                    "subroutine", "function", "program", "module",
                    "submodule", "procedure", "interface", "type", "do",
                    "if", "select", "associate", "block", "blockdata",
                    "where", "forall", "critical", "team", "enum", NULL};
                bool split = false;
                for (int k = 0; endSuffixes[k]; ++k)
                    if (suffix == endSuffixes[k]) split = true;
                if (split) {
                    Token e;
                    e.kind = Token::Ident;
                    e.text = "end";
                    e.lower = "end";
                    e.line = line;
                    Token s;
                    s.kind = Token::Ident;
                    s.text = suffix;
                    s.lower = suffix;
                    s.line = line;
                    out.push_back(e);
                    out.push_back(s);
                    continue;
                }
            }
            out.push_back(t);
            continue;
        }
        if (std::isdigit(c) ||
            (c == '.' && i + 1 < text.size() &&
             std::isdigit(static_cast<unsigned char>(text[i + 1])))) {
            size_t b = i;
            if (text[i] == '.') ++i;
            while (i < text.size() &&
                   std::isdigit(static_cast<unsigned char>(text[i])))
                ++i;
            if (i < text.size() && text[i] == '.') {
                ++i;
                while (i < text.size() &&
                       std::isdigit(static_cast<unsigned char>(text[i])))
                    ++i;
            }
            if (i < text.size() &&
                (text[i] == 'e' || text[i] == 'E' || text[i] == 'd' ||
                 text[i] == 'D')) {
                size_t save = i;
                ++i;
                if (i < text.size() && (text[i] == '+' || text[i] == '-'))
                    ++i;
                size_t digits = i;
                while (i < text.size() &&
                       std::isdigit(static_cast<unsigned char>(text[i])))
                    ++i;
                if (i == digits) i = save;
            }
            if (i < text.size() && text[i] == '_') {
                ++i;
                while (i < text.size()) {
                    unsigned char d = static_cast<unsigned char>(text[i]);
                    if (std::isalnum(d) || d == '_') ++i;
                    else break;
                }
            }
            Token t;
            t.kind = Token::Number;
            t.text = text.substr(b, i - b);
            t.lower = lowerAscii(t.text);
            t.line = line;
            out.push_back(t);
            continue;
        }
        if (c == '\'' || c == '"') {
            char q = static_cast<char>(c);
            ++i;
            std::string val;
            while (i < text.size()) {
                if (text[i] == q) {
                    if (i + 1 < text.size() && text[i + 1] == q) {
                        val.push_back(q);
                        i += 2;
                        continue;
                    }
                    ++i;
                    break;
                }
                val.push_back(text[i++]);
            }
            Token t;
            t.kind = Token::String;
            t.text = val;
            t.lower = lowerAscii(val);
            t.line = line;
            out.push_back(t);
            continue;
        }
        if (c == '.') {
            size_t j = i + 1;
            if (j < text.size() &&
                std::isalpha(static_cast<unsigned char>(text[j]))) {
                ++j;
                while (j < text.size() &&
                       std::isalpha(static_cast<unsigned char>(text[j])))
                    ++j;
                if (j < text.size() && text[j] == '.') {
                    Token t;
                    t.kind = Token::Punct;
                    t.text = text.substr(i, j - i + 1);
                    t.lower = lowerAscii(t.text);
                    t.line = line;
                    out.push_back(t);
                    i = j + 1;
                    continue;
                }
            }
        }
        std::string two;
        if (i + 1 < text.size()) two = text.substr(i, 2);
        if (two == "::" || two == "=>" || two == "==" || two == "/=" ||
            two == "<=" || two == ">=" || two == "//" || two == "**") {
            Token t;
            t.kind = Token::Punct;
            t.text = two;
            t.lower = two;
            t.line = line;
            out.push_back(t);
            i += 2;
            continue;
        }
        Token t;
        t.kind = Token::Punct;
        t.text = std::string(1, static_cast<char>(c));
        t.lower = t.text;
        t.line = line;
        out.push_back(t);
        ++i;
    }
}

void Scanner::addLogicalStatement(const std::string& text, int fileId,
                                  int startLine, int endLine,
                                  std::vector<Stmt>& out) const {
    std::vector<std::string> parts;
    splitSemicolons(text, parts);
    for (size_t k = 0; k < parts.size(); ++k) {
        Stmt st;
        st.fileId = fileId;
        st.line = startLine;
        st.endLine = endLine;
        tokenize(parts[k], fileId, startLine, st.toks);
        if (!st.toks.empty()) out.push_back(st);
    }
}

bool Scanner::buildStatements(int fileId) {
    SourceFile& sf = files[fileId];
    if (sf.parsed) return true;
    std::string content;
    std::string err;
    if (!readTextFile(sf.path, content, err)) {
        diag("Cannot read source file: " + err, fileId, 0);
        sf.parsed = true;
        return false;
    }
    std::vector<std::string> lines;
    {
        size_t start = 0;
        for (size_t i = 0; i < content.size(); ++i) {
            if (content[i] == '\n') {
                std::string line = content.substr(start, i - start);
                if (!line.empty() && line[line.size() - 1] == '\r')
                    line.erase(line.size() - 1);
                lines.push_back(line);
                start = i + 1;
            }
        }
        if (start < content.size()) {
            std::string line = content.substr(start);
            if (!line.empty() && line[line.size() - 1] == '\r')
                line.erase(line.size() - 1);
            lines.push_back(line);
        }
    }

    const bool fixed = sf.fixed;
    if (fixed) {
        std::string buf;
        bool hasBuf = false;
        char quote = 0;
        int startLine = 0;
        for (size_t li = 0; li < lines.size(); ++li) {
            int lineNo = static_cast<int>(li + 1);
            const std::string& raw = lines[li];
            if (raw.empty()) continue;
            char first = raw[0];
            if (first == 'C' || first == 'c' || first == '*' || first == '!')
                continue;
            std::string trimmedLine = trim(raw);
            if (!trimmedLine.empty() && trimmedLine[0] == '#') {
                ++countPreprocessorLines;
                continue;
            }
            bool cont = raw.size() > 5 && raw[5] != ' ' && raw[5] != '0';
            std::string code;
            if (raw.size() > 6) {
                size_t end = std::min<size_t>(raw.size(), 72);
                if (end > 6) code = raw.substr(6, end - 6);
            }
            std::string text = removeComment(code, quote);
            std::string t = trim(text);
            if (t.empty() && !cont) {
                if (hasBuf) {
                    addLogicalStatement(buf, fileId, startLine, lineNo, sf.stmts);
                    buf.clear();
                    hasBuf = false;
                    quote = 0;
                    startLine = 0;
                }
                continue;
            }
            if (cont) {
                if (!hasBuf) {
                    diag("Continuation line without an opening statement",
                         fileId, lineNo);
                    continue;
                }
                buf += text;
            } else {
                if (hasBuf) {
                    addLogicalStatement(buf, fileId, startLine, lineNo, sf.stmts);
                    buf.clear();
                    hasBuf = false;
                    quote = 0;
                    startLine = 0;
                }
                if (!t.empty()) {
                    buf = text;
                    hasBuf = true;
                    startLine = lineNo;
                }
            }
        }
        if (hasBuf) {
            addLogicalStatement(buf, fileId, startLine,
                                static_cast<int>(lines.size()), sf.stmts);
        }
    } else {
        std::string buf;
        bool pending = false;
        char quote = 0;
        int startLine = 0;
        for (size_t li = 0; li < lines.size(); ++li) {
            int lineNo = static_cast<int>(li + 1);
            const std::string& raw = lines[li];
            std::string trimmedLine = trim(raw);
            if (!trimmedLine.empty() && trimmedLine[0] == '#') {
                ++countPreprocessorLines;
                // A quoted #include is handled as an ordinary include.
                std::string low = lowerAscii(trimmedLine);
                if (startsWith(low, "#include")) {
                    size_t q1 = trimmedLine.find_first_of("\"'");
                    if (q1 != std::string::npos) {
                        char q = trimmedLine[q1];
                        size_t q2 = trimmedLine.find(q, q1 + 1);
                        if (q2 != std::string::npos) {
                            Stmt st;
                            st.fileId = fileId;
                            st.line = lineNo;
                            st.endLine = lineNo;
                            Token a;
                            a.kind = Token::Ident;
                            a.text = "include";
                            a.lower = "include";
                            a.line = lineNo;
                            Token b;
                            b.kind = Token::String;
                            b.text = trimmedLine.substr(q1 + 1, q2 - q1 - 1);
                            b.lower = lowerAscii(b.text);
                            b.line = lineNo;
                            st.toks.push_back(a);
                            st.toks.push_back(b);
                            sf.stmts.push_back(st);
                        }
                    }
                }
                continue;
            }
            std::string text = removeComment(raw, quote);
            std::string t = trim(text);
            if (t.empty()) {
                if (pending) {
                    // Comment and blank lines can occur inside a continuation.
                    continue;
                }
                continue;
            }
            bool continued = false;
            // Trailing & is a continuation marker; in a character context the
            // quote state remains open across the continuation.
            {
                std::string r = text;
                while (!r.empty() &&
                       std::isspace(static_cast<unsigned char>(r[r.size() - 1])))
                    r.erase(r.size() - 1);
                if (!r.empty() && r[r.size() - 1] == '&') {
                    continued = true;
                    r.erase(r.size() - 1);
                    text = r;
                }
            }
            // Remove leading whitespace and the optional leading ampersand.
            size_t k = 0;
            while (k < text.size() &&
                   std::isspace(static_cast<unsigned char>(text[k])))
                ++k;
            if (k < text.size() && text[k] == '&') ++k;
            text = text.substr(k);
            if (!pending) {
                startLine = lineNo;
                buf.clear();
                quote = 0;
            }
            buf += text;
            if (continued) {
                pending = true;
                continue;
            }
            pending = false;
            addLogicalStatement(buf, fileId, startLine, lineNo, sf.stmts);
            buf.clear();
            quote = 0;
            startLine = 0;
        }
        if (!buf.empty()) {
            addLogicalStatement(buf, fileId, startLine,
                                static_cast<int>(lines.size()), sf.stmts);
        }
    }
    sf.parsed = true;
    return true;
}

bool Scanner::ensureLoaded(int fileId) {
    if (fileId < 0 || fileId >= static_cast<int>(files.size())) return false;
    if (files[fileId].parsed) return true;
    return buildStatements(fileId);
}

bool Scanner::includeInfo(const Stmt& st, std::string& includeName) const {
    int i = coreStart(st);
    if (i >= static_cast<int>(st.toks.size())) return false;
    if (st.toks[i].kind != Token::Ident) return false;
    if (st.toks[i].lower != "include") return false;
    ++i;
    if (i < static_cast<int>(st.toks.size()) && st.toks[i].text == "::") ++i;
    if (i >= static_cast<int>(st.toks.size())) return false;
    if (st.toks[i].kind != Token::String) return false;
    includeName = st.toks[i].text;
    return true;
}

bool Scanner::resolveIncludePath(const std::string& fromFile,
                                 const std::string& includeName,
                                 std::string& outPath) {
    std::string p = includeName;
    for (size_t i = 0; i < p.size(); ++i)
        if (p[i] == '\\') p[i] = '/';
    if (isAbsolutePath(p)) {
        p = normalizeDisplayPath(p);
        if (fileExists(p)) {
            outPath = p;
            return true;
        }
        diag("Included file not found: " + includeName, -1, 0);
        return false;
    }
    std::vector<std::string> search;
    std::string d = pathDirName(fromFile);
    if (!d.empty()) search.push_back(d);
    for (size_t i = 0; i < opt.includeDirs.size(); ++i)
        search.push_back(opt.includeDirs[i]);
    if (!opt.inputDir.empty()) search.push_back(opt.inputDir);
    // Also try the current working directory as a last resort when no
    // directory was supplied (compiler semantics vary).
    search.push_back(".");
    for (size_t i = 0; i < search.size(); ++i) {
        std::string cand = normalizeDisplayPath(joinPath(search[i], p));
        if (fileExists(cand)) {
            outPath = cand;
            return true;
        }
    }
    diag("Included file not found: " + includeName, -1, 0);
    return false;
}

void Scanner::prescanIncludes(int fileId, std::set<int>& stack) {
    ensureLoaded(fileId);
    if (stack.find(fileId) != stack.end()) return;
    stack.insert(fileId);
    for (size_t i = 0; i < files[fileId].stmts.size(); ++i) {
        std::string inc;
        if (!includeInfo(files[fileId].stmts[i], inc)) continue;
        std::string path;
        if (!resolveIncludePath(files[fileId].path, inc, path)) continue;
        int parentFixed = files[fileId].fixed ? 1 : 0;
        int includeMode =
            isSourceExtension(pathExtension(path)) ? -1 : parentFixed;
        int tid = addFile(path, includeMode, false);
        files[tid].isIncluded = true;
        files[fileId].includePaths.push_back(path);
        if (stack.find(tid) == stack.end()) prescanIncludes(tid, stack);
    }
    stack.erase(fileId);
}

std::vector<Stmt> Scanner::expandFile(int fileId, std::set<int>& stack) {
    std::vector<Stmt> out;
    ensureLoaded(fileId);
    if (stack.find(fileId) != stack.end()) {
        diag("Recursive include detected for " + files[fileId].display,
             fileId, 0);
        return out;
    }
    stack.insert(fileId);
    for (size_t i = 0; i < files[fileId].stmts.size(); ++i) {
        const Stmt& st = files[fileId].stmts[i];
        std::string inc;
        if (includeInfo(st, inc)) {
            std::string path;
            if (!resolveIncludePath(files[fileId].path, inc, path)) continue;
            int parentFixed = files[fileId].fixed ? 1 : 0;
            int includeMode =
                isSourceExtension(pathExtension(path)) ? -1 : parentFixed;
            int tid = addFile(path, includeMode, false);
            files[tid].isIncluded = true;
            if (stack.find(tid) != stack.end()) {
                diag("Recursive include of " + path, fileId, st.line);
                continue;
            }
            std::vector<Stmt> sub = expandFile(tid, stack);
            out.insert(out.end(), sub.begin(), sub.end());
        } else {
            out.push_back(st);
        }
    }
    stack.erase(fileId);
    return out;
}

// ---------------------------------------------------------------------------
// Parser helpers
// ---------------------------------------------------------------------------

int Scanner::coreStart(const Stmt& st) const {
    int i = 0;
    const int n = static_cast<int>(st.toks.size());
    if (i < n && st.toks[i].kind == Token::Number &&
        st.toks[i].text.find('.') == std::string::npos) {
        ++i;
    }
    if (i + 1 < n && st.toks[i].kind == Token::Ident &&
        st.toks[i + 1].text == ":") {
        i += 2;
    }
    return i;
}

std::string Scanner::tokenText(const Stmt& st, int i) const {
    if (i < 0 || i >= static_cast<int>(st.toks.size())) return std::string();
    return st.toks[i].text;
}

bool Scanner::isKeyword(const Stmt& st, int i, const char* k) const {
    if (i < 0 || i >= static_cast<int>(st.toks.size())) return false;
    return st.toks[i].kind == Token::Ident && st.toks[i].lower == k;
}

int Scanner::findMatchingParen(const std::vector<Token>& t, int open) const {
    if (open < 0 || open >= static_cast<int>(t.size())) return -1;
    char want = 0;
    if (t[open].text == "(") want = ')';
    else if (t[open].text == "[") want = ']';
    else return -1;
    int depth = 0;
    for (int i = open; i < static_cast<int>(t.size()); ++i) {
        if (t[i].text == "(" || t[i].text == "[") ++depth;
        else if (t[i].text == ")" || t[i].text == "]") {
            --depth;
            if (depth == 0) {
                if (t[i].text.size() == 1 && t[i].text[0] == want) return i;
                return -1;
            }
        }
    }
    return -1;
}

void Scanner::splitTopLevel(const std::vector<Token>& t, int a, int b,
                            std::vector<std::pair<int, int> >& parts) const {
    if (a > b) std::swap(a, b);
    int depth = 0;
    int start = a;
    for (int i = a; i < b; ++i) {
        if (t[i].text == "(" || t[i].text == "[") ++depth;
        else if (t[i].text == ")" || t[i].text == "]") {
            if (depth > 0) --depth;
        } else if (t[i].text == "," && depth == 0) {
            if (i > start) parts.push_back(std::make_pair(start, i));
            start = i + 1;
        }
    }
    if (b > start) parts.push_back(std::make_pair(start, b));
}

std::string Scanner::tokensToSource(const std::vector<Token>& t, size_t a,
                                    size_t b) const {
    std::string out;
    if (b > t.size()) b = t.size();
    for (size_t i = a; i < b; ++i) {
        const Token& cur = t[i];
        if (i == a) {
            out += cur.text;
            continue;
        }
        const Token& prev = t[i - 1];
        bool noSpace = false;
        if (cur.text == "," || cur.text == ")" || cur.text == "]" ||
            cur.text == "%" || cur.text == "::" || cur.text == "(") {
            noSpace = true;
        }
        if (prev.text == "(" || prev.text == "[" || prev.text == "%" ||
            prev.text == "::") {
            noSpace = true;
        }
        if (cur.text == "(" && prev.kind == Token::Ident) noSpace = true;
        if (cur.text == "%" || prev.text == "%") noSpace = true;
        if (!noSpace) out += " ";
        out += cur.text;
    }
    return out;
}

std::string Scanner::joinTokens(const std::vector<Token>& t, size_t a,
                                size_t b) const {
    std::string out;
    for (size_t i = a; i < b && i < t.size(); ++i) {
        if (i) out += " ";
        out += t[i].text;
    }
    return out;
}

bool Scanner::isTypeSpecKeyword(const std::string& k) const {
    return k == "integer" || k == "real" || k == "double" ||
           k == "complex" || k == "logical" || k == "character" ||
           k == "type" || k == "class" || k == "procedure";
}

bool Scanner::isDeclarationKeyword(const std::string& k) const {
    if (isTypeSpecKeyword(k)) return true;
    return k == "dimension" || k == "allocatable" || k == "pointer" ||
           k == "target" || k == "optional" || k == "parameter" ||
           k == "save" || k == "intent" || k == "value" || k == "volatile" ||
           k == "asynchronous" || k == "contiguous" || k == "codimension" ||
           k == "protected" || k == "external" || k == "intrinsic" ||
           k == "import" || k == "common" || k == "equivalence" ||
           k == "data" || k == "namelist" || k == "format";
}

bool Scanner::isAttrKeyword(const std::string& k) const {
    return k == "allocatable" || k == "asynchronous" || k == "bind" ||
           k == "codimension" || k == "contiguous" || k == "dimension" ||
           k == "external" || k == "intent" || k == "intrinsic" ||
           k == "optional" || k == "parameter" || k == "pointer" ||
           k == "private" || k == "public" || k == "protected" ||
           k == "save" || k == "target" || k == "value" || k == "volatile" ||
           k == "pass" || k == "nopass" || k == "non_overridable" ||
           k == "deferred" || k == "abstract" || k == "extends";
}

bool Scanner::isIoKeyword(const std::string& k) const {
    return k == "read" || k == "write" || k == "print" || k == "open" ||
           k == "close" || k == "inquire" || k == "rewind" ||
           k == "backspace" || k == "endfile" || k == "flush" ||
           k == "wait";
}

bool Scanner::isIntrinsicSubroutine(const std::string& k) const {
    static const char* names[] = {
        "cpu_time", "date_and_time", "execute_command_line", "get_command",
        "get_command_argument", "get_environment_variable", "move_alloc",
        "mvbits", "random_number", "random_seed", "system_clock",
        "put_command_line", "flush", "wait", "get_pid", NULL};
    for (int i = 0; names[i]; ++i)
        if (k == names[i]) return true;
    return false;
}

bool Scanner::isIntrinsicModuleName(const std::string& k) const {
    return k == "iso_c_binding" || k == "iso_fortran_env" ||
           k == "ieee_arithmetic" || k == "ieee_exceptions" ||
           k == "ieee_features";
}

// ---------------------------------------------------------------------------
// Name lookup: modules, use association, host association
// ---------------------------------------------------------------------------

const ScopeNames& Scanner::moduleAll(int moduleId) {
    std::map<int, ScopeNames>::const_iterator it =
        moduleAllCache.find(moduleId);
    if (it != moduleAllCache.end()) return it->second;
    if (moduleAllBuilding.find(moduleId) != moduleAllBuilding.end()) {
        static const ScopeNames empty;
        return empty;
    }
    moduleAllBuilding.insert(moduleId);
    ScopeNames scope;
    if (moduleId >= 0 && moduleId < static_cast<int>(modules.size())) {
        ModuleUnit& mod = modules[moduleId];
        for (size_t k = 0; k < mod.varIds.size(); ++k) {
            const Variable& v = vars[mod.varIds[k]];
            scope.vars[v.lower] = Entity(EntityVar, mod.varIds[k]);
        }
        for (size_t k = 0; k < mod.procIds.size(); ++k) {
            const Procedure& p = procs[mod.procIds[k]];
            scope.procs[p.lower] = Entity(EntityProc, mod.procIds[k]);
        }
        addUseImportsToScope(mod.uses, scope, "module " + mod.name, mod.line);
    }
    moduleAllCache[moduleId] = scope;
    moduleAllBuilding.erase(moduleId);
    return moduleAllCache[moduleId];
}

const ScopeNames& Scanner::modulePublic(int moduleId) {
    std::map<int, ScopeNames>::const_iterator it =
        modulePublicCache.find(moduleId);
    if (it != modulePublicCache.end()) return it->second;
    ScopeNames out;
    if (moduleId >= 0 && moduleId < static_cast<int>(modules.size())) {
        const ModuleUnit& mod = modules[moduleId];
        const ScopeNames& all = moduleAll(moduleId);
        std::map<std::string, Entity>::const_iterator vi;
        for (vi = all.vars.begin(); vi != all.vars.end(); ++vi) {
            if (moduleEntityVisible(mod, vi->first))
                out.vars[vi->first] = vi->second;
        }
        std::map<std::string, Entity>::const_iterator pi;
        for (pi = all.procs.begin(); pi != all.procs.end(); ++pi) {
            if (moduleEntityVisible(mod, pi->first))
                out.procs[pi->first] = pi->second;
        }
    }
    modulePublicCache[moduleId] = out;
    return modulePublicCache[moduleId];
}

void Scanner::addUseImportsToScope(const std::vector<UseStmt>& uses,
                                   ScopeNames& scope,
                                   const std::string& where,
                                   int lineHint) {
    (void)where;
    (void)lineHint;
    for (size_t ui = 0; ui < uses.size(); ++ui) {
        const UseStmt& u = uses[ui];
        if (u.intrinsicModule || isIntrinsicModuleName(u.moduleName))
            continue;
        std::map<std::string, int>::const_iterator mi =
            moduleIndex.find(lowerAscii(u.moduleName));
        if (mi == moduleIndex.end()) {
            diag("USE module not found in scanned source: " + u.moduleName,
                 -1, u.line);
            continue;
        }
        int mid = mi->second;
        const ScopeNames& pub = modulePublic(mid);

        std::set<std::string> renamedOrig;
        for (size_t k = 0; k < u.items.size(); ++k) {
            if (u.items[k].first == "operator" ||
                u.items[k].first == "assignment")
                continue;
            if (u.items[k].first != u.items[k].second)
                renamedOrig.insert(u.items[k].second);
        }

        if (u.only) {
            for (size_t k = 0; k < u.items.size(); ++k) {
                std::string local = u.items[k].first;
                std::string orig = u.items[k].second;
                if (local == "operator" || local == "assignment" ||
                    local == "use" || local == "only")
                    continue;
                bool found = false;
                std::map<std::string, Entity>::const_iterator vi =
                    pub.vars.find(orig);
                if (vi != pub.vars.end()) {
                    if (scope.vars.find(local) == scope.vars.end())
                        scope.vars[local] = vi->second;
                    found = true;
                }
                std::map<std::string, Entity>::const_iterator pi =
                    pub.procs.find(orig);
                if (pi != pub.procs.end()) {
                    if (scope.procs.find(local) == scope.procs.end())
                        scope.procs[local] = pi->second;
                    found = true;
                }
                if (!found && moduleHasPublicType(mid, orig)) found = true;
                if (!found)
                    diag("USE ONLY entity not found in module " +
                             u.moduleName + ": " + orig,
                         -1, u.line);
            }
        } else {
            std::map<std::string, Entity>::const_iterator vi;
            for (vi = pub.vars.begin(); vi != pub.vars.end(); ++vi) {
                if (renamedOrig.find(vi->first) != renamedOrig.end())
                    continue;
                if (scope.vars.find(vi->first) == scope.vars.end())
                    scope.vars[vi->first] = vi->second;
            }
            std::map<std::string, Entity>::const_iterator pi;
            for (pi = pub.procs.begin(); pi != pub.procs.end(); ++pi) {
                if (renamedOrig.find(pi->first) != renamedOrig.end())
                    continue;
                if (scope.procs.find(pi->first) == scope.procs.end())
                    scope.procs[pi->first] = pi->second;
            }
            for (size_t k = 0; k < u.items.size(); ++k) {
                std::string local = u.items[k].first;
                std::string orig = u.items[k].second;
                if (local == orig || local == "use" || local == "only")
                    continue;
                vi = pub.vars.find(orig);
                if (vi != pub.vars.end()) {
                    scope.vars[local] = vi->second;
                    continue;
                }
                pi = pub.procs.find(orig);
                if (pi != pub.procs.end()) {
                    scope.procs[local] = pi->second;
                    continue;
                }
                if (!moduleHasPublicType(mid, orig))
                    diag("Renamed USE entity not found in module " +
                             u.moduleName + ": " + orig,
                         -1, u.line);
            }
        }
    }
}

const ScopeNames& Scanner::procScope(int procId) {
    std::map<int, ScopeNames>::const_iterator it =
        procScopeCache.find(procId);
    if (it != procScopeCache.end()) return it->second;
    if (procScopeBuilding.find(procId) != procScopeBuilding.end()) {
        static const ScopeNames empty;
        return empty;
    }
    procScopeBuilding.insert(procId);
    ScopeNames s;
    if (procId < 0 || procId >= static_cast<int>(procs.size())) {
        procScopeBuilding.erase(procId);
        procScopeCache[procId] = s;
        return procScopeCache[procId];
    }
    Procedure& p = procs[procId];
    for (size_t k = 0; k < p.varIds.size(); ++k) {
        const Variable& v = vars[p.varIds[k]];
        s.vars[v.lower] = Entity(EntityVar, p.varIds[k]);
    }
    for (size_t k = 0; k < p.childProcIds.size(); ++k) {
        int cid = p.childProcIds[k];
        const Procedure& c = procs[cid];
        s.procs[c.lower] = Entity(EntityProc, cid);
    }
    if (p.hostModule >= 0) {
        const ScopeNames& host = moduleAll(p.hostModule);
        std::map<std::string, Entity>::const_iterator vi;
        for (vi = host.vars.begin(); vi != host.vars.end(); ++vi)
            if (s.vars.find(vi->first) == s.vars.end())
                s.vars[vi->first] = vi->second;
        std::map<std::string, Entity>::const_iterator pi;
        for (pi = host.procs.begin(); pi != host.procs.end(); ++pi)
            if (s.procs.find(pi->first) == s.procs.end())
                s.procs[pi->first] = pi->second;
    }
    if (p.parentProc >= 0) {
        const ScopeNames& host = procScope(p.parentProc);
        std::map<std::string, Entity>::const_iterator vi;
        for (vi = host.vars.begin(); vi != host.vars.end(); ++vi)
            if (s.vars.find(vi->first) == s.vars.end())
                s.vars[vi->first] = vi->second;
        std::map<std::string, Entity>::const_iterator pi;
        for (pi = host.procs.begin(); pi != host.procs.end(); ++pi)
            if (s.procs.find(pi->first) == s.procs.end())
                s.procs[pi->first] = pi->second;
    }
    addUseImportsToScope(p.uses, s, "procedure " + p.name, p.line);
    if (p.recursive && s.procs.find(p.lower) == s.procs.end())
        s.procs[p.lower] = Entity(EntityProc, p.id);
    procScopeBuilding.erase(procId);
    procScopeCache[procId] = s;
    return procScopeCache[procId];
}

int Scanner::lookupProcedure(int procId, const std::string& name,
                             std::vector<int>& candidates, bool& indirect) {
    indirect = false;
    candidates.clear();
    const ScopeNames& s = procScope(procId);
    std::map<std::string, Entity>::const_iterator vi = s.vars.find(name);
    if (vi != s.vars.end()) {
        const Variable& v = vars[vi->second.id];
        if (v.scopeKind == VarResult) {
            std::map<std::string, Entity>::const_iterator pi =
                s.procs.find(name);
            if (pi != s.procs.end()) {
                candidates.push_back(pi->second.id);
                return 1;
            }
        }
        indirect = true;
        return 0;
    }
    std::map<std::string, Entity>::const_iterator pi = s.procs.find(name);
    if (pi != s.procs.end()) {
        // An explicit interface block declares the shape of a procedure; the
        // executable definition may be a standalone procedure in the same
        // scanned project. Prefer that definition over the interface-only
        // declaration so the call graph reaches real bodies.
        if (procs[pi->second.id].isInterface &&
            !procs[pi->second.id].isGeneric) {
            std::map<std::string, std::vector<int> >::const_iterator gi =
                globalProcIndex.find(name);
            if (gi != globalProcIndex.end() && !gi->second.empty()) {
                candidates = gi->second;
                return static_cast<int>(candidates.size());
            }
        }
        candidates.push_back(pi->second.id);
        return 1;
    }
    std::map<std::string, std::vector<int> >::const_iterator gi =
        globalProcIndex.find(name);
    if (gi != globalProcIndex.end() && !gi->second.empty()) {
        candidates = gi->second;
        return static_cast<int>(candidates.size());
    }
    return 0;
}

bool Scanner::acceptsArguments(int procId, int actual) const {
    if (actual < 0) return true;
    if (procId < 0 || procId >= static_cast<int>(procs.size())) return false;
    const Procedure& p = procs[procId];
    int maxArgs = static_cast<int>(p.argNames.size());
    int minArgs = 0;
    for (size_t k = 0; k < p.argIds.size(); ++k) {
        const Variable& v = vars[p.argIds[k]];
        if (lowerAscii(v.attrs).find("optional") == std::string::npos)
            ++minArgs;
    }
    return actual <= maxArgs && actual >= minArgs;
}

// ---------------------------------------------------------------------------
// Call and variable-reference extraction
// ---------------------------------------------------------------------------

int Scanner::firstTopLevelAssignment(const std::vector<Token>& t,
                                     int start) const {
    int depth = 0;
    for (int i = start; i < static_cast<int>(t.size()); ++i) {
        if (t[i].text == "(" || t[i].text == "[") ++depth;
        else if (t[i].text == ")" || t[i].text == "]") {
            if (depth > 0) --depth;
        } else if (depth == 0 &&
                   (t[i].text == "=" || t[i].text == "=>")) {
            return i;
        }
    }
    return -1;
}

int Scanner::argCountAt(const std::vector<Token>& t, int open) const {
    int close = findMatchingParen(t, open);
    if (close < 0 || close <= open + 1) return 0;
    std::vector<std::pair<int, int> > parts;
    splitTopLevel(t, open + 1, close, parts);
    return static_cast<int>(parts.size());
}

int Scanner::assignmentActionStart(const Stmt& st) const {
    const std::vector<Token>& t = st.toks;
    int cs = coreStart(st);
    int n = static_cast<int>(t.size());
    if (cs >= n) return cs;
    const std::string& k = t[cs].lower;
    if (k == "if" || k == "where" || k == "forall") {
        if (cs + 1 < n && t[cs + 1].text == "(") {
            int close = findMatchingParen(t, cs + 1);
            if (close > cs && close + 1 <= n) return close + 1;
        }
        return cs + 1;
    }
    if (k == "do") return cs + 1;
    return cs;
}

void Scanner::collectCalls(const Stmt& st, Procedure& p, int stmtIndex) {
    const std::vector<Token>& t = st.toks;
    int n = static_cast<int>(t.size());
    const ScopeNames& scope = procScope(p.id);

    // CALL statements.
    for (int i = 0; i < n; ++i) {
        if (t[i].kind != Token::Ident || t[i].lower != "call") continue;
        int j = i + 1;
        if (j >= n || t[j].kind != Token::Ident) continue;
        if (j + 1 < n && t[j + 1].text == "%") {
            std::string nm = t[j].text;
            if (j + 2 < n && t[j + 2].kind == Token::Ident)
                nm += "%" + t[j + 2].text;
            CallSite cs;
            cs.sourceName = nm;
            cs.nameLower = lowerAscii(nm);
            cs.functionStyle = false;
            cs.line = st.line;
            cs.stmtIndex = stmtIndex;
            cs.status = "type-bound";
            if (j + 3 < n && t[j + 3].text == "(") {
                cs.tokenOpen = j + 3;
                cs.tokenClose = findMatchingParen(t, cs.tokenOpen);
                cs.argCount = argCountAt(t, cs.tokenOpen);
            }
            p.calls.push_back(cs);
            ++countIndirectCalls;
            continue;
        }
        std::string name = t[j].text;
        std::string ln = lowerAscii(name);
        CallSite cs;
        cs.sourceName = name;
        cs.nameLower = ln;
        cs.functionStyle = false;
        cs.line = st.line;
        cs.stmtIndex = stmtIndex;
        if (j + 1 < n && t[j + 1].text == "(") {
            cs.tokenOpen = j + 1;
            cs.tokenClose = findMatchingParen(t, cs.tokenOpen);
            cs.argCount = argCountAt(t, cs.tokenOpen);
        }
        bool indirect = false;
        std::vector<int> cand;
        int count = lookupProcedure(p.id, ln, cand, indirect);
        if (indirect) {
            cs.status = "indirect";
            ++countIndirectCalls;
        } else if (count == 0) {
            if (isIntrinsicSubroutine(ln)) {
                cs.status = "intrinsic";
                ++countIntrinsicCalls;
            } else {
                cs.status = "unresolved";
                ++countUnresolvedCalls;
            }
        } else {
            if (cand.size() > 1) {
                std::vector<int> filtered;
                for (size_t k = 0; k < cand.size(); ++k)
                    if (acceptsArguments(cand[k], cs.argCount))
                        filtered.push_back(cand[k]);
                if (!filtered.empty()) cand.swap(filtered);
            }
            cs.targets = cand;
            if (cand.size() == 1) {
                cs.status = "resolved";
                ++countResolvedCalls;
            } else {
                cs.status = "ambiguous";
                ++countAmbiguousCalls;
            }
        }
        p.calls.push_back(cs);
    }

    // Function references in expressions.  Only project procedures that are
    // visible in this scope are considered; Fortran intrinsics are ignored
    // unless the project defines a matching function.
    static const char* nonFunctionWords[] = {
        "if", "else", "elseif", "do", "while", "select", "selectcase",
        "case", "where", "elsewhere", "forall", "allocate", "deallocate",
        "nullify", "associate", "type", "class", "procedure", "function",
        "subroutine", "call", "end", "read", "write", "print", "open",
        "close", "inquire", "rewind", "backspace", "endfile", "flush",
        "wait", "return", "stop", "then", "result", "bind", "common",
        "save", "intent", "dimension", "optional", "parameter", "pointer",
        "allocatable", "target", "use", "implicit", "character", "integer",
        "real", "double", "complex", "logical", NULL};
    for (int i = 0; i + 1 < n; ++i) {
        if (t[i].kind != Token::Ident || t[i + 1].text != "(") continue;
        if (i > 0 && t[i - 1].text == "%") continue;
        if (i > 0 && t[i - 1].kind == Token::Ident &&
            t[i - 1].lower == "call")
            continue;
        const std::string& ln = t[i].lower;
        bool blocked = false;
        for (int k = 0; nonFunctionWords[k]; ++k)
            if (ln == nonFunctionWords[k]) blocked = true;
        if (blocked) continue;
        std::map<std::string, Entity>::const_iterator vi =
            scope.vars.find(ln);
        if (vi != scope.vars.end()) {
            const Variable& v = vars[vi->second.id];
            if (v.scopeKind != VarResult ||
                scope.procs.find(ln) == scope.procs.end())
                continue;
        }
        bool indirect = false;
        std::vector<int> cand;
        int count = lookupProcedure(p.id, ln, cand, indirect);
        if (indirect || count == 0) continue;
        std::vector<int> fns;
        for (size_t k = 0; k < cand.size(); ++k)
            if (procs[cand[k]].kind == ProcFunction) fns.push_back(cand[k]);
        if (fns.empty()) continue;
        CallSite cs;
        cs.sourceName = t[i].text;
        cs.nameLower = ln;
        cs.functionStyle = true;
        cs.line = st.line;
        cs.stmtIndex = stmtIndex;
        cs.tokenOpen = i + 1;
        cs.tokenClose = findMatchingParen(t, cs.tokenOpen);
        if (cs.tokenClose < 0) continue;
        cs.argCount = argCountAt(t, cs.tokenOpen);
        if (fns.size() > 1) {
            std::vector<int> filtered;
            for (size_t k = 0; k < fns.size(); ++k)
                if (acceptsArguments(fns[k], cs.argCount))
                    filtered.push_back(fns[k]);
            if (!filtered.empty()) fns.swap(filtered);
        }
        cs.targets = fns;
        if (fns.size() == 1) {
            cs.status = "resolved";
            ++countResolvedCalls;
        } else {
            cs.status = "ambiguous";
            ++countAmbiguousCalls;
        }
        p.calls.push_back(cs);
    }
}

void Scanner::collectVariableUses(const Stmt& st, Procedure& p,
                                  int stmtIndex,
                                  const std::vector<CallSite>& callSites) {
    const std::vector<Token>& t = st.toks;
    int n = static_cast<int>(t.size());
    if (n == 0) return;
    const ScopeNames& scope = procScope(p.id);
    int cs = coreStart(st);
    if (cs >= n) return;
    std::string kw = t[cs].kind == Token::Ident ? t[cs].lower : "";

    std::vector<int> depth(static_cast<size_t>(n), 0);
    {
        int d = 0;
        for (int i = 0; i < n; ++i) {
            depth[i] = d;
            if (t[i].text == "(" || t[i].text == "[") ++d;
            else if (t[i].text == ")" || t[i].text == "]") {
                if (d > 0) --d;
            }
        }
    }

    int eq = firstTopLevelAssignment(t, cs);
    int lhsStart = assignmentActionStart(st);
    std::vector<std::pair<int, int> > argRanges;
    for (size_t k = 0; k < callSites.size(); ++k) {
        if (callSites[k].stmtIndex == stmtIndex &&
            callSites[k].tokenOpen >= 0 && callSites[k].tokenClose >
                                                callSites[k].tokenOpen) {
            argRanges.push_back(std::make_pair(callSites[k].tokenOpen,
                                               callSites[k].tokenClose));
        }
    }

    int ioListStart = -1;
    if (kw == "read") {
        int j = cs + 1;
        if (j < n && t[j].text == "(") {
            int close = findMatchingParen(t, j);
            if (close > j) ioListStart = close + 1;
        } else {
            int d = 0;
            for (int k = j; k < n; ++k) {
                if (t[k].text == "(" || t[k].text == "[") ++d;
                else if (t[k].text == ")" || t[k].text == "]") {
                    if (d > 0) --d;
                } else if (d == 0 && t[k].text == ",") {
                    ioListStart = k + 1;
                    break;
                }
            }
        }
    }

    std::map<int, int> accessByVar;
    std::map<int, std::string> localNameByVar;
    for (int i = 0; i < n; ++i) {
        if (t[i].kind != Token::Ident) continue;
        if (i > 0 && t[i - 1].text == "%") continue;
        if (i + 1 < n && t[i + 1].text == "=" && i > 0 &&
            (t[i - 1].text == "(" || t[i - 1].text == ","))
            continue;
        if (i > 0 && t[i - 1].kind == Token::Ident &&
            t[i - 1].lower == "call" && i + 1 < n &&
            t[i + 1].text == "(")
            continue;
        std::map<std::string, Entity>::const_iterator vi =
            scope.vars.find(t[i].lower);
        if (vi == scope.vars.end()) continue;
        int vid = vi->second.id;
        int access = 1; // read
        if (eq >= 0 && i >= lhsStart && i < eq && depth[i] == 0)
            access |= 2; // write
        if (kw == "read" && ioListStart >= 0 && i >= ioListStart) {
            if (depth[i] == 0) access = (access & ~1) | 2;
            else access |= 2;
        }
        for (size_t r = 0; r < argRanges.size(); ++r) {
            if (i > argRanges[r].first && i < argRanges[r].second)
                access |= 4; // passed as an actual argument
        }
        std::map<int, int>::iterator ai = accessByVar.find(vid);
        if (ai == accessByVar.end()) {
            accessByVar[vid] = access;
            localNameByVar[vid] = t[i].text;
        } else {
            ai->second |= access;
        }
    }
    for (std::map<int, int>::const_iterator ai = accessByVar.begin();
         ai != accessByVar.end(); ++ai) {
        VarUse u;
        u.varId = ai->first;
        u.procId = p.id;
        u.line = st.line;
        u.access = ai->second;
        u.localName = localNameByVar[ai->first];
        p.varUses.push_back(u);
        vars[u.varId].uses.push_back(u);
    }
}

void Scanner::analyzeProcedure(int procId) {
    if (procId < 0 || procId >= static_cast<int>(procs.size())) return;
    Procedure& p = procs[procId];
    if (p.isInterface) return;
    for (size_t si = 0; si < p.stmts.size(); ++si) {
        collectCalls(p.stmts[si], p, static_cast<int>(si));
        int cs = coreStart(p.stmts[si]);
        if (cs < static_cast<int>(p.stmts[si].toks.size()) &&
            p.stmts[si].toks[cs].kind == Token::Ident &&
            isIoKeyword(p.stmts[si].toks[cs].lower)) {
            p.ioSites.push_back(
                IoSite(p.stmts[si].toks[cs].lower, p.stmts[si].line));
        }
    }
    for (size_t si = 0; si < p.stmts.size(); ++si)
        collectVariableUses(p.stmts[si], p, static_cast<int>(si), p.calls);
}

void Scanner::resolveCallsAndVariables() {
    moduleIndex.clear();
    for (size_t i = 0; i < modules.size(); ++i) {
        moduleIndex[modules[i].lower] = static_cast<int>(i);
    }
    globalProcIndex.clear();
    for (size_t i = 0; i < procs.size(); ++i) {
        if (procs[i].hostModule < 0 && procs[i].parentProc < 0 &&
            procs[i].kind != ProcProgram)
            globalProcIndex[procs[i].lower].push_back(static_cast<int>(i));
    }
    for (size_t i = 0; i < procs.size(); ++i) {
        analyzeProcedure(static_cast<int>(i));
        if (!procs.empty())
            progress.update(70 +
                            static_cast<size_t>(25 * (i + 1) /
                                                procs.size()));
    }
}

void Scanner::buildCallerIndex() {
    callers.clear();
    for (size_t i = 0; i < procs.size(); ++i) {
        const Procedure& p = procs[i];
        std::set<int> seen;
        for (size_t c = 0; c < p.calls.size(); ++c) {
            for (size_t t = 0; t < p.calls[c].targets.size(); ++t) {
                int target = p.calls[c].targets[t];
                if (seen.insert(target).second)
                    callers[target].push_back(static_cast<int>(i));
            }
        }
        for (size_t g = 0; g < p.genericTargetIds.size(); ++g) {
            int target = p.genericTargetIds[g];
            if (seen.insert(target).second)
                callers[target].push_back(static_cast<int>(i));
        }
    }
}

void Scanner::computeReachability() {
    for (size_t i = 0; i < procs.size(); ++i) {
        procs[i].reachable = false;
        procs[i].reachDepth = -1;
    }
    if (entryProcId < 0 || entryProcId >= static_cast<int>(procs.size()))
        return;
    std::vector<int> q;
    procs[entryProcId].reachable = true;
    procs[entryProcId].reachDepth = 0;
    q.push_back(entryProcId);
    for (size_t head = 0; head < q.size(); ++head) {
        int pid = q[head];
        int depth = procs[pid].reachDepth;
        const Procedure& p = procs[pid];
        for (size_t c = 0; c < p.calls.size(); ++c) {
            for (size_t t = 0; t < p.calls[c].targets.size(); ++t) {
                int target = p.calls[c].targets[t];
                if (target < 0 || target >= static_cast<int>(procs.size()))
                    continue;
                if (!procs[target].reachable) {
                    procs[target].reachable = true;
                    procs[target].reachDepth = depth + 1;
                    q.push_back(target);
                }
            }
        }
        for (size_t t = 0; t < p.genericTargetIds.size(); ++t) {
            int target = p.genericTargetIds[t];
            if (target < 0 || target >= static_cast<int>(procs.size()))
                continue;
            if (!procs[target].reachable) {
                procs[target].reachable = true;
                procs[target].reachDepth = depth + 1;
                q.push_back(target);
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Project driver and report helpers
// ---------------------------------------------------------------------------

bool Scanner::run() {
    if (opt.inputDir.empty()) {
        std::cerr << "error: no input directory\n";
        return false;
    }
    if (!dirExists(opt.inputDir)) {
        std::cerr << "error: input directory not found: "
                  << normalizeDisplayPath(opt.inputDir) << "\n";
        return false;
    }
    if (opt.entry.empty()) opt.entry = "main.f90";
    progress.begin(1, 2, "Scan", 100, "%");

    std::vector<std::string> found;
    collectFilesRecursive(opt.inputDir, found);
    std::sort(found.begin(), found.end());
    std::vector<int> initialFiles;
    for (size_t i = 0; i < found.size(); ++i) {
        std::string ext = pathExtension(found[i]);
        if (!isSourceExtension(ext)) continue;
        int id = addFile(found[i], -1, false);
        initialFiles.push_back(id);
    }

    // Resolve the entry file.  A bare name is matched case-insensitively
    // against every scanned source file; a path may also be given relative to
    // the input directory.
    std::string entry = normalizeDisplayPath(opt.entry);
    std::string entryLower = lowerAscii(entry);
    int entryId = -1;
    if (isAbsolutePath(entry) && fileExists(entry)) {
        entryId = addFile(entry, -1, true);
    } else {
        std::string joined = joinPath(opt.inputDir, entry);
        if (fileExists(joined)) entryId = addFile(joined, -1, true);
    }
    if (entryId < 0) {
        std::vector<std::string> matches;
        for (size_t i = 0; i < initialFiles.size(); ++i) {
            int id = initialFiles[i];
            std::string p = normalizeDisplayPath(files[id].display);
            std::string pl = lowerAscii(p);
            std::string b = pathBaseName(p);
            if (lowerAscii(b) == entryLower || pl == entryLower ||
                endsWith(pl, "/" + entryLower)) {
                matches.push_back(p);
            }
        }
        if (!matches.empty()) {
            std::sort(matches.begin(), matches.end());
            entryId = fileIndex[fileKey(matches[0])];
        } else {
            // The requested entry may be a file that was not enumerated
            // because of an unusual extension.
            std::string joined = joinPath(opt.inputDir, entry);
            if (fileExists(joined)) {
                entryId = addFile(joined, -1, true);
            }
        }
    }
    if (entryId < 0) {
        std::cerr << "error: entry file not found: " << entry << "\n";
        std::cerr << "       use --input and --entry to point at main.f90\n";
        progress.fail("entry file not found");
        return false;
    }
    files[entryId].isEntry = true;
    entryFileId = entryId;
    progress.update(5);

    // Read every source file and pre-scan includes, so included files are
    // never mistaken for independent top-level compilation units.
    for (size_t i = 0; i < initialFiles.size(); ++i)
        ensureLoaded(initialFiles[i]);
    ensureLoaded(entryId);
    std::set<int> stack;
    for (size_t i = 0; i < initialFiles.size(); ++i)
        prescanIncludes(initialFiles[i], stack);
    prescanIncludes(entryId, stack);
    progress.update(15);

    // Parse every non-included source file.  The entry file is always parsed.
    int parseTotal = 0;
    for (size_t i = 0; i < files.size(); ++i) {
        if (!isSourceExtension(pathExtension(files[i].path))) continue;
        if (!files[i].isIncluded || static_cast<int>(i) == entryId)
            ++parseTotal;
    }
    int parseDone = 0;
    for (size_t i = 0; i < files.size(); ++i) {
        if (!files[i].isIncluded || static_cast<int>(i) == entryId) {
            if (!isSourceExtension(pathExtension(files[i].path))) continue;
            if (files[i].isIncluded && static_cast<int>(i) == entryId) {
                // Fall through: the explicit entry file wins.
            }
            std::set<int> expStack;
            std::vector<Stmt> expanded = expandFile(static_cast<int>(i),
                                                    expStack);
            parseTopLevel(expanded);
            ++parseDone;
            if (parseTotal > 0)
                progress.update(15 +
                                static_cast<size_t>(55 * parseDone /
                                                   parseTotal));
        }
    }
    finalizeModuleVisibility();
    resolveGenericInterfaces();
    progress.update(70);

    for (size_t i = 0; i < procs.size(); ++i) {
        if (procs[i].kind == ProcProgram && procs[i].fileId == entryId) {
            entryProcId = static_cast<int>(i);
            break;
        }
    }
    if (entryProcId < 0) {
        std::cerr << "error: no PROGRAM unit found in entry file: "
                  << files[entryId].display << "\n";
        progress.fail("no PROGRAM unit in entry file");
        return false;
    }

    resolveCallsAndVariables();
    computeReachability();
    buildCallerIndex();
    progress.update(98);
    progress.finish("scan complete");
    if (!generateReports()) return false;

    int reachableCount = 0;
    for (size_t i = 0; i < procs.size(); ++i)
        if (procs[i].reachable) ++reachableCount;
    std::cout << "forscan " << kVersion << "\n";
    std::cout << "  entry: " << files[entryId].display << "\n";
    std::cout << "  modules: " << modules.size()
              << ", procedures: " << procs.size()
              << ", variables: " << vars.size()
              << ", reachable procedures: " << reachableCount << "\n";
    std::cout << "  markdown: " << opt.outputDir << " ("
              << markdownFileCount << " numbered files, max "
              << opt.maxMdLines << " lines each)\n";
    return true;
}

// ---------------------------------------------------------------------------
// Display helpers
// ---------------------------------------------------------------------------

static std::string htmlEscape(const std::string& s) {
    std::string r;
    for (size_t i = 0; i < s.size(); ++i) {
        switch (s[i]) {
            case '&': r += "&amp;"; break;
            case '<': r += "&lt;"; break;
            case '>': r += "&gt;"; break;
            case '|': r += "&#124;"; break;
            case '\n': r += " "; break;
            case '\r': break;
            case '\t': r += " "; break;
            default: r += s[i];
        }
    }
    return r;
}

static std::string mdCode(const std::string& s) {
    return "<code>" + htmlEscape(s) + "</code>";
}

static std::string mdText(const std::string& s) {
    return htmlEscape(s);
}

static std::string jsonEscape(const std::string& s) {
    std::string r;
    for (size_t i = 0; i < s.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        switch (c) {
            case '"': r += "\\\""; break;
            case '\\': r += "\\\\"; break;
            case '\b': r += "\\b"; break;
            case '\f': r += "\\f"; break;
            case '\n': r += "\\n"; break;
            case '\r': r += "\\r"; break;
            case '\t': r += "\\t"; break;
            default:
                if (c < 0x20) {
                    static const char hex[] = "0123456789abcdef";
                    unsigned int v = static_cast<unsigned int>(c);
                    r += "\\u";
                    r += hex[(v >> 12) & 0xF];
                    r += hex[(v >> 8) & 0xF];
                    r += hex[(v >> 4) & 0xF];
                    r += hex[v & 0xF];
                } else {
                    r += static_cast<char>(c);
                }
        }
    }
    return r;
}

static std::string joinStrings(const std::vector<std::string>& v,
                               const std::string& sep) {
    std::string out;
    for (size_t i = 0; i < v.size(); ++i) {
        if (i) out += sep;
        out += v[i];
    }
    return out;
}

static std::string accessWords(int mask) {
    std::vector<std::string> w;
    if (mask & 1) w.push_back("R");
    if (mask & 2) w.push_back("W");
    if (mask & 4) w.push_back("arg");
    return joinStrings(w, "+");
}

const Procedure* Scanner::procPtr(int id) const {
    if (id < 0 || id >= static_cast<int>(procs.size())) return NULL;
    return &procs[id];
}

Procedure* Scanner::procPtr(int id) {
    if (id < 0 || id >= static_cast<int>(procs.size())) return NULL;
    return &procs[id];
}

const ModuleUnit* Scanner::modulePtr(int id) const {
    if (id < 0 || id >= static_cast<int>(modules.size())) return NULL;
    return &modules[id];
}

ModuleUnit* Scanner::modulePtr(int id) {
    if (id < 0 || id >= static_cast<int>(modules.size())) return NULL;
    return &modules[id];
}

const Variable* Scanner::varPtr(int id) const {
    if (id < 0 || id >= static_cast<int>(vars.size())) return NULL;
    return &vars[id];
}

Variable* Scanner::varPtr(int id) {
    if (id < 0 || id >= static_cast<int>(vars.size())) return NULL;
    return &vars[id];
}

std::string Scanner::location(int fileId, int line) const {
    if (fileId < 0 || fileId >= static_cast<int>(files.size())) return "-";
    std::string p = relativeToRoot(opt.inputDir, files[fileId].display);
    std::ostringstream os;
    os << p;
    if (line > 0) os << ":" << line;
    return os.str();
}

std::string Scanner::varDisplay(int varId) const {
    const Variable* v = varPtr(varId);
    if (!v) return "?";
    if (v->scopeKind == VarModule && v->ownerModule >= 0) {
        const ModuleUnit* m = modulePtr(v->ownerModule);
        if (m) return m->name + "::" + v->name;
    }
    if (v->scopeKind == VarCommon && !v->commonBlock.empty()) {
        return "common/" + v->commonBlock + "/" + v->name;
    }
    if (v->ownerProc >= 0) {
        const Procedure* p = procPtr(v->ownerProc);
        if (p) {
            if (p->hostModule >= 0 && modulePtr(p->hostModule))
                return modulePtr(p->hostModule)->name + "::" + p->name +
                       "::" + v->name;
            return p->name + "::" + v->name;
        }
    }
    return v->name;
}

std::string Scanner::procDisplay(int procId) const {
    const Procedure* p = procPtr(procId);
    if (!p) return "?";
    std::string kind;
    if (p->isGeneric) kind = "generic interface";
    else if (p->kind == ProcProgram) kind = "program";
    else if (p->kind == ProcFunction) kind = "function";
    else kind = "subroutine";
    std::string s = kind + " " + p->name;
    if (p->hostModule >= 0 && modulePtr(p->hostModule))
        s += " (module " + modulePtr(p->hostModule)->name + ")";
    else if (p->parentProc >= 0 && procPtr(p->parentProc))
        s += " (internal to " + procPtr(p->parentProc)->name + ")";
    return s;
}

std::string Scanner::typeDisplay(int typeId) const {
    if (typeId < 0 || typeId >= static_cast<int>(types.size())) return "?";
    const TypeDef& t = types[typeId];
    std::string s = "type " + t.name;
    if (t.ownerModule >= 0 && modulePtr(t.ownerModule))
        s += " (module " + modulePtr(t.ownerModule)->name + ")";
    else if (t.ownerProc >= 0 && procPtr(t.ownerProc))
        s += " (inside " + procPtr(t.ownerProc)->name + ")";
    return s;
}

std::string Scanner::siteList(int varId, int accessMask,
                              bool reachableOnly, size_t maxItems) const {
    std::set<std::string> sites;
    for (size_t k = 0; k < vars[varId].uses.size(); ++k) {
        const VarUse& u = vars[varId].uses[k];
        if ((u.access & accessMask) == 0) continue;
        if (u.procId < 0 || u.procId >= static_cast<int>(procs.size()))
            continue;
        if (reachableOnly && !procs[u.procId].reachable) continue;
        std::string name = procs[u.procId].name;
        if (procs[u.procId].hostModule >= 0 &&
            procs[u.procId].hostModule < static_cast<int>(modules.size()))
            name = modules[procs[u.procId].hostModule].name + "::" + name;
        std::ostringstream os;
        os << name << ":" << u.line;
        sites.insert(os.str());
    }
    if (sites.empty()) return "none";
    std::vector<std::string> list(sites.begin(), sites.end());
    if (maxItems > 0 && list.size() > maxItems) {
        size_t extra = list.size() - maxItems;
        list.resize(maxItems);
        std::ostringstream os;
        for (size_t k = 0; k < list.size(); ++k) {
            if (k) os << ", ";
            os << list[k];
        }
        os << " (+" << extra << " more)";
        return os.str();
    }
    return joinStrings(list, ", ");
}

std::string Scanner::groupedSiteList(const std::vector<int>& varIds,
                                     int accessMask, bool reachableOnly,
                                     size_t maxItems) const {
    std::set<std::string> sites;
    for (size_t vi = 0; vi < varIds.size(); ++vi) {
        int varId = varIds[vi];
        if (varId < 0 || varId >= static_cast<int>(vars.size())) continue;
        for (size_t k = 0; k < vars[varId].uses.size(); ++k) {
            const VarUse& u = vars[varId].uses[k];
            if ((u.access & accessMask) == 0) continue;
            if (u.procId < 0 || u.procId >= static_cast<int>(procs.size()))
                continue;
            if (reachableOnly && !procs[u.procId].reachable) continue;
            std::string name = procs[u.procId].name;
            if (procs[u.procId].hostModule >= 0 &&
                procs[u.procId].hostModule < static_cast<int>(modules.size()))
                name = modules[procs[u.procId].hostModule].name + "::" + name;
            std::ostringstream os;
            os << name << ":" << u.line;
            sites.insert(os.str());
        }
    }
    if (sites.empty()) return "none";
    std::vector<std::string> list(sites.begin(), sites.end());
    if (maxItems > 0 && list.size() > maxItems) {
        size_t extra = list.size() - maxItems;
        list.resize(maxItems);
        std::ostringstream os;
        for (size_t k = 0; k < list.size(); ++k) {
            if (k) os << ", ";
            os << list[k];
        }
        os << " (+" << extra << " more)";
        return os.str();
    }
    return joinStrings(list, ", ");
}

// ---------------------------------------------------------------------------
// Markdown report
// ---------------------------------------------------------------------------

std::string Scanner::useText(const UseStmt& u) const {
    std::string s;
    if (u.intrinsicModule) s += "intrinsic ";
    s += u.moduleName;
    if (u.only) {
        s += ", only: ";
        std::vector<std::string> items;
        for (size_t i = 0; i < u.items.size(); ++i) {
            if (u.items[i].first == u.items[i].second)
                items.push_back(u.items[i].first);
            else
                items.push_back(u.items[i].first + " => " +
                                u.items[i].second);
        }
        s += items.empty() ? "(empty)" : joinStrings(items, ", ");
    } else if (!u.items.empty()) {
        s += ", renamed: ";
        std::vector<std::string> items;
        for (size_t i = 0; i < u.items.size(); ++i)
            items.push_back(u.items[i].first + " => " + u.items[i].second);
        s += joinStrings(items, ", ");
    } else {
        s += " (all public entities)";
    }
    return s;
}

bool Scanner::isPersistentCandidate(int varId) const {
    if (varId < 0 || varId >= static_cast<int>(vars.size())) return false;
    const Variable& v = vars[varId];
    if (v.isParameter) return false;
    if (v.scopeKind == VarModule || v.scopeKind == VarCommon) return true;
    if (v.scopeKind == VarArg || v.scopeKind == VarResult) return false;
    if (v.isSave) return true;
    if (v.ownerProc >= 0 && v.ownerProc < static_cast<int>(procs.size()) &&
        procs[v.ownerProc].kind == ProcProgram)
        return true;
    return false;
}

bool Scanner::generateReports() {
    if (opt.outputDir.empty()) opt.outputDir = "forscan_output";
    if (!makeDirectories(opt.outputDir)) {
        std::cerr << "error: cannot create output directory: "
                  << normalizeDisplayPath(opt.outputDir) << "\n";
        return false;
    }
    std::string tempMdPath =
        joinPath(opt.outputDir, "project_interfaces_and_variables.md.tmp");
    OutFile md;
    if (!md.open(tempMdPath, true)) {
        std::cerr << "error: cannot open temporary report for writing: "
                  << tempMdPath
                  << "\n";
        return false;
    }
    progress.begin(2, 2, "Markdown", procs.size() + 10, "steps");
    writeMdHeader(md);
    progress.advance(1);
    writeMdCallTree(md);
    progress.advance(1);
    writeMdModules(md);
    progress.advance(1);
    writeMdTypes(md);
    progress.advance(1);
    writeMdProcedures(md);
    writeMdVariables(md);
    progress.advance(1);
    writeMdCheckpoint(md);
    progress.advance(1);
    writeMdDiagnostics(md);
    progress.advance(1);
    md.line("## Appendix A. Method and limitations");
    md.line();
    md.line("This is static source analysis, not a compiler run. It parses "
            "Fortran free/fixed form, module and procedure declarations, "
            "USE associations, CALL statements and expression-level function "
            "references. It does not type-check code, evaluate the C "
            "preprocessor, or inspect object files.");
    md.line();
    md.line("- The scanner never sends source, identifiers or reports over "
            "the network and contains no telemetry.");
    md.line("- Quoted `INCLUDE` statements and quoted `#include` lines are "
            "expanded locally. Other preprocessor directives are skipped, "
            "while code in all conditional branches is retained.");
    md.line("- Explicit `INTERFACE` blocks are parsed. Generic interfaces "
            "are documented with their specific targets and are followed as "
            "call-graph edges. `ABSTRACT INTERFACE` blocks are skipped and "
            "counted; an unresolved CALL may still be an external procedure "
            "declared through a form this scanner does not model.");
    md.line("- Procedure pointers, procedure dummy arguments, type-bound "
            "procedure calls and calls constructed by preprocessor macros "
            "cannot be resolved statically. They are marked indirect, "
            "type-bound or unresolved where detected.");
    md.line("- A function reference is recognised only when its name is "
            "followed by `(` and resolves to a project procedure. Array "
            "indexing with the same spelling is excluded through the symbol "
            "table, but this remains a heuristic rather than full semantic "
            "analysis.");
    md.line("- Fortran is case-insensitive; names are compared in ASCII "
            "lower case. The spelling shown is from the first declaration.");
    md.line("- For COMMON, declarations in each procedure are represented "
            "separately; the checkpoint section groups members by block name.");
    md.line();
    progress.advance(1);
    bool mdOk = md.good();
    md.close();
    if (!mdOk) {
        std::cerr << "error: failed while writing report\n";
        progress.fail("failed while writing Markdown");
        return false;
    }
    size_t fileCount = 0;
    std::string splitError;
    if (!splitMarkdownReport(tempMdPath, opt.outputDir, opt.maxMdLines,
                             fileCount, splitError)) {
        std::cerr << "error: failed while splitting Markdown report: "
                  << splitError << "\n";
        progress.fail("failed while splitting Markdown");
        return false;
    }
    markdownFileCount = fileCount;
    removeFileQuiet(tempMdPath);
    progress.advance(1);
    if (!writeJsonReport(joinPath(opt.outputDir, "project_model.json"))) {
        progress.fail("failed while writing JSON");
        return false;
    }
    progress.advance(1);
    progress.finish("Markdown and JSON complete");
    return true;
}

void Scanner::writeMdHeader(OutFile& md) {
    int reachableCount = 0;
    int programs = 0;
    int subroutines = 0;
    int functions = 0;
    int callStatements = 0;
    int functionRefs = 0;
    int resolvedCalls = 0;
    int ambiguousCalls = 0;
    int unresolvedCalls = 0;
    int indirectCalls = 0;
    int intrinsicCalls = 0;
    for (size_t i = 0; i < procs.size(); ++i) {
        const Procedure& p = procs[i];
        if (p.reachable) ++reachableCount;
        if (p.kind == ProcProgram) ++programs;
        else if (p.kind == ProcSubroutine) ++subroutines;
        else ++functions;
        for (size_t c = 0; c < p.calls.size(); ++c) {
            const CallSite& call = p.calls[c];
            if (call.functionStyle) ++functionRefs;
            else ++callStatements;
            if (call.status == "resolved") ++resolvedCalls;
            else if (call.status == "ambiguous") ++ambiguousCalls;
            else if (call.status == "unresolved") ++unresolvedCalls;
            else if (call.status == "indirect" ||
                     call.status == "type-bound")
                ++indirectCalls;
            else if (call.status == "intrinsic") ++intrinsicCalls;
        }
    }
    int sourceFiles = 0;
    int includeFiles = 0;
    for (size_t i = 0; i < files.size(); ++i) {
        std::string ext = pathExtension(files[i].path);
        if (isSourceExtension(ext)) ++sourceFiles;
        if (isIncludeExtension(ext)) ++includeFiles;
    }

    md.line("# Fortran Project Interface and Variable Reference");
    md.line();
    md.line("Generated by **forscan " + std::string(kVersion) +
            "** from local Fortran source.");
    md.line();
    md.line("> **Handling note.** This report is derived from solver source "
            "and may contain proprietary identifiers, paths, type names and "
            "interface structure. It was produced locally by the scanner. "
            "The scanner has no network code and no telemetry; keep this "
            "report inside the authorised development environment.");
    md.line();
    md.line("This document is an interface and variable map intended for "
            "secondary development, especially checkpoint/restart work. It "
            "is not a replacement for the source or for compiler checks.");
    md.line();
    md.line("## Contents");
    md.line();
    md.line("1. Scan summary");
    md.line("2. Reachable call chain");
    md.line("3. Modules and module interfaces");
    md.line("4. Derived types");
    md.line("5. Procedure interfaces");
    md.line("6. Variable index");
    md.line("7. Checkpoint-oriented state inventory");
    md.line("8. Diagnostics and unresolved references");
    md.line();
    md.line("## 1. Scan summary");
    md.line();
    md.line("| Item | Value |");
    md.line("|---|---|");
    md.line("| Source root | " + mdCode(opt.inputDir) + " |");
    md.line("| Entry file | " +
            mdCode(entryFileId >= 0 ? files[entryFileId].display
                                   : std::string("(none)")) +
            " |");
    md.line("| Entry program | " +
            mdCode(entryProcId >= 0 ? procs[entryProcId].name
                                   : std::string("(none)")) +
            " |");
    md.line("| Fortran source files discovered | " +
            std::to_string(sourceFiles) + " |");
    md.line("| Include files discovered | " +
            std::to_string(includeFiles) + " |");
    md.line("| Modules | " + std::to_string(modules.size()) + " |");
    md.line("| Derived types | " + std::to_string(types.size()) + " |");
    md.line("| Programs / subroutines / functions | " +
            std::to_string(programs) + " / " +
            std::to_string(subroutines) + " / " +
            std::to_string(functions) + " |");
    md.line("| Procedures reachable from entry | " +
            std::to_string(reachableCount) + " |");
    md.line("| Variables found | " + std::to_string(vars.size()) + " |");
    md.line("| CALL statements / function references | " +
            std::to_string(callStatements) + " / " +
            std::to_string(functionRefs) + " |");
    md.line("| Resolved / ambiguous / unresolved calls | " +
            std::to_string(resolvedCalls) + " / " +
            std::to_string(ambiguousCalls) + " / " +
            std::to_string(unresolvedCalls) + " |");
    md.line("| Indirect/type-bound / intrinsic calls | " +
            std::to_string(indirectCalls) + " / " +
            std::to_string(intrinsicCalls) + " |");
    md.line("| Abstract/unparsed INTERFACE blocks skipped | " +
            std::to_string(countInterfacesSkipped) + " |");
    md.line("| Preprocessor directive lines skipped | " +
            std::to_string(countPreprocessorLines) + " |");
    md.line("| Parser diagnostics | " +
            std::to_string(diagnostics.size()) + " |");
    md.line();
    md.line("**Reachability rule.** The entry program is the root. A "
            "procedure is reachable when a resolved CALL statement or "
            "resolved function reference from a reachable procedure points "
            "to it. The report still lists every parsed procedure and "
            "variable, with a reachable flag, so symbols outside the current "
            "call path can still be inspected.");
    md.line();
}

void Scanner::writeCallTreeRec(OutFile& md, int procId, int depth,
                               std::set<int>& expanded,
                               const std::string& edge) {
    if (procId < 0 || procId >= static_cast<int>(procs.size())) return;
    const Procedure& p = procs[procId];
    std::string kind = p.kind == ProcProgram
                           ? "program"
                           : (p.kind == ProcFunction ? "function"
                                                     : "subroutine");
    std::string line;
    line.append(static_cast<size_t>(depth * 2), ' ');
    line += "- ";
    if (!edge.empty()) line += "[" + edge + "] ";
    line += "**" + kind + " " + p.name + "**";
    if (p.hostModule >= 0 && modulePtr(p.hostModule))
        line += " [module " + modulePtr(p.hostModule)->name + "]";
    if (p.parentProc >= 0 && procPtr(p.parentProc))
        line += " [internal to " + procPtr(p.parentProc)->name + "]";
    line += " (source: " + location(p.fileId, p.line) + ")";
    if (p.reachable) {
        std::ostringstream ds;
        ds << p.reachDepth;
        line += " [depth " + ds.str() + "]";
    }
    md.line(line);
    if (expanded.find(procId) != expanded.end()) {
        md.line(std::string(static_cast<size_t>((depth + 1) * 2), ' ') +
                "- (already expanded in an earlier branch)");
        return;
    }
    expanded.insert(procId);
    for (size_t c = 0; c < p.calls.size(); ++c) {
        const CallSite& call = p.calls[c];
        for (size_t t = 0; t < call.targets.size(); ++t) {
            int target = call.targets[t];
            if (target < 0 || target >= static_cast<int>(procs.size())) continue;
            if (!procs[target].reachable) continue;
            std::ostringstream es;
            es << (call.functionStyle ? "fn ref" : "call") << " at line "
               << call.line << " as " << call.sourceName;
            writeCallTreeRec(md, target, depth + 1, expanded, es.str());
        }
    }
    for (size_t g = 0; g < p.genericTargetIds.size(); ++g) {
        int target = p.genericTargetIds[g];
        if (target < 0 || target >= static_cast<int>(procs.size())) continue;
        if (!procs[target].reachable) continue;
        std::string label = "generic target";
        writeCallTreeRec(md, target, depth + 1, expanded, label);
    }
}

void Scanner::writeMdCallTree(OutFile& md) {
    md.line("## 2. Reachable call chain");
    md.line();
    md.line("The tree starts at the entry program. A procedure is expanded "
            "the first time it appears; later appearances are marked "
            "`already expanded` so the tree remains finite in the presence "
            "of recursion and shared subroutines. Function references are "
            "shown as `fn ref`; all other edges come from CALL statements.");
    md.line();
    if (entryProcId < 0) {
        md.line("No entry program was identified.");
        md.line();
        return;
    }
    std::set<int> expanded;
    writeCallTreeRec(md, entryProcId, 0, expanded, "");
    md.line();
}

void Scanner::writeMdModules(OutFile& md) {
    md.line("## 3. Modules and module interfaces");
    md.line();
    md.line("Each module lists its USE associations, module variables, "
            "derived types and procedures. Full procedure signatures are in "
            "section 5. Visibility is the effective PUBLIC/PRIVATE status "
            "after module-level statements and declaration attributes.");
    md.line();
    for (size_t mi = 0; mi < modules.size(); ++mi) {
        const ModuleUnit& mod = modules[mi];
        md.line("### Module " + mdCode(mod.name));
        md.line();
        md.line("- Source: " + mdCode(location(mod.fileId, mod.line)));
        md.line("- Default accessibility: " +
                std::string(mod.defaultPrivate ? "private" : "public"));
        md.line("- USE associations:");
        if (mod.uses.empty()) {
            md.line("  - none");
        } else {
            for (size_t k = 0; k < mod.uses.size(); ++k)
                md.line("  - " + mdCode(useText(mod.uses[k])));
        }
        if (!mod.publicNames.empty()) {
            std::vector<std::string> names(mod.publicNames.begin(),
                                           mod.publicNames.end());
            md.line("- Explicit PUBLIC names: " +
                    joinStrings(names, ", "));
        }
        if (!mod.privateNames.empty()) {
            std::vector<std::string> names(mod.privateNames.begin(),
                                           mod.privateNames.end());
            md.line("- Explicit PRIVATE names: " +
                    joinStrings(names, ", "));
        }
        md.line();
        md.line("#### Module variables");
        md.line();
        if (mod.varIds.empty()) {
            md.line("None.");
        } else {
            md.line("| Name | Type | Dimensions | Attributes | Intent | Visibility | Declaration | Initializer |");
            md.line("|---|---|---|---|---|---|---|---|");
            for (size_t k = 0; k < mod.varIds.size(); ++k) {
                const Variable& v = vars[mod.varIds[k]];
                md.line("| " + mdCode(v.name) + " | " +
                        mdCode(v.typeSpec) + " | " + mdCode(v.dims) + " | " +
                        mdCode(v.attrs) + " | " + mdCode(v.intent) + " | " +
                        (v.isPublic ? "public" : "private") + " | " +
                        mdCode(location(v.fileId, v.line)) + " | " +
                        mdCode(v.hasInit ? v.initText : "") + " |");
            }
        }
        md.line();
        md.line("#### Derived types declared in this module");
        md.line();
        if (mod.typeIds.empty()) {
            md.line("None.");
        } else {
            md.line("| Type | Visibility | Components | Source |");
            md.line("|---|---|---|---|");
            for (size_t k = 0; k < mod.typeIds.size(); ++k) {
                const TypeDef& td = types[mod.typeIds[k]];
                md.line("| " + mdCode(td.name) + " | " +
                        std::string(td.isPublic ? "public" : "private") +
                        " | " + std::to_string(td.components.size()) + " | " +
                        mdCode(location(td.fileId, td.line)) + " |");
            }
        }
        md.line();
        md.line("#### Module procedures");
        md.line();
        if (mod.procIds.empty()) {
            md.line("None.");
        } else {
            md.line("| Kind | Procedure | Visibility | Reachable | Depth | Flags | Source |");
            md.line("|---|---|---|---|---|---|---|");
            for (size_t k = 0; k < mod.procIds.size(); ++k) {
                const Procedure& p = procs[mod.procIds[k]];
                std::vector<std::string> flags;
                if (p.recursive) flags.push_back("recursive");
                if (p.pure) flags.push_back("pure");
                if (p.elemental) flags.push_back("elemental");
                if (p.isInterface) flags.push_back("interface");
                if (p.isGeneric) flags.push_back("generic");
                std::ostringstream ds;
                if (p.reachable) ds << p.reachDepth;
                md.line("| " + std::string(p.kind == ProcFunction
                                               ? "function"
                                               : (p.kind == ProcProgram
                                                      ? "program"
                                                      : "subroutine")) +
                        " | " + mdCode(p.name) + " | " +
                        std::string(p.isPublic ? "public" : "private") +
                        " | " + std::string(p.reachable ? "yes" : "no") +
                        " | " + (p.reachable ? ds.str() : std::string("-")) +
                        " | " + mdText(joinStrings(flags, ", ")) + " | " +
                        mdCode(location(p.fileId, p.line)) + " |");
            }
        }
        md.line();
        if (mod.uses.empty() && mod.varIds.empty() &&
            mod.procIds.empty() && mod.typeIds.empty()) {
            md.line("(This module contains no parsable interface items.)");
            md.line();
        }
    }
    if (modules.empty()) {
        md.line("No modules were found.");
        md.line();
    }
}

void Scanner::writeMdTypes(OutFile& md) {
    md.line("## 4. Derived types");
    md.line();
    if (types.empty()) {
        md.line("No derived types were found.");
        md.line();
        return;
    }
    for (size_t ti = 0; ti < types.size(); ++ti) {
        const TypeDef& td = types[ti];
        md.line("### " + mdCode(typeDisplay(static_cast<int>(ti))));
        md.line();
        md.line("- Source: " + mdCode(location(td.fileId, td.line)));
        md.line("- Visibility at module scope: " +
                std::string(td.isPublic ? "public" : "private"));
        md.line();
        if (td.components.empty()) {
            md.line("No components were parsed.");
        } else {
            md.line("| Component | Type | Dimensions | Attributes | Intent | Initializer | Line |");
            md.line("|---|---|---|---|---|---|---|");
            for (size_t k = 0; k < td.components.size(); ++k) {
                const Component& c = td.components[k];
                md.line("| " + mdCode(c.name) + " | " +
                        mdCode(c.typeSpec) + " | " + mdCode(c.dims) + " | " +
                        mdCode(c.attrs) + " | " + mdCode(c.intent) + " | " +
                        mdCode(c.hasInit ? c.initText : "") + " | " +
                        std::to_string(c.line) + " |");
            }
        }
        md.line();
    }
}

void Scanner::writeMdProcedure(OutFile& md, int procId) {
    const Procedure& p = procs[procId];
    std::string kind = p.kind == ProcProgram
                           ? "program"
                           : (p.kind == ProcFunction ? "function"
                                                     : "subroutine");
    md.line("### " + std::string(p.isGeneric ? "generic interface" : kind) +
            " " + p.name);
    md.line();
    md.line("- **Source:** " + mdCode(location(p.fileId, p.line)) +
            (p.endLine > 0
                 ? " (ends near line " + std::to_string(p.endLine) + ")"
                 : ""));
    md.line("- **Kind:** " + kind);
    if (p.hostModule >= 0 && modulePtr(p.hostModule))
        md.line("- **Module:** " + mdCode(modulePtr(p.hostModule)->name));
    if (p.parentProc >= 0 && procPtr(p.parentProc))
        md.line("- **Host procedure:** " + mdCode(procPtr(p.parentProc)->name));
    std::string vis;
    if (p.kind == ProcProgram) vis = "entry program";
    else if (p.parentProc >= 0) vis = "internal (local to its host)";
    else if (p.hostModule >= 0)
        vis = p.isPublic ? "public module procedure"
                         : "private module procedure";
    else vis = "external project procedure";
    md.line("- **Visibility:** " + vis);
    md.line("- **Reachable from entry:** " +
            std::string(p.reachable
                            ? "yes"
                            : "no"));
    if (p.isGeneric)
        md.line("- **Generic interface:** yes (`INTERFACE` block with "
                "specific procedure targets)");
    else if (p.isInterface)
        md.line("- **Interface-only declaration:** yes (no executable body "
                "was in the scanned source)");
    if (p.reachable)
        md.line("- **Reach depth:** " + std::to_string(p.reachDepth));
    {
        std::vector<std::string> flags;
        if (p.recursive) flags.push_back("recursive");
        if (p.pure) flags.push_back("pure");
        if (p.elemental) flags.push_back("elemental");
        if (p.isInterface) flags.push_back("interface only");
        if (p.isGeneric) flags.push_back("generic interface");
        if (!flags.empty())
            md.line("- **Flags:** " + joinStrings(flags, ", "));
    }
    if (!p.calls.empty()) {
        md.line("- **Callees:** " +
                mdCode(std::to_string(p.calls.size()) + " call/reference site(s); see table below"));
    }
    {
        std::map<int, std::vector<int> >::const_iterator ci =
            callers.find(p.id);
        if (ci != callers.end() && !ci->second.empty()) {
            std::vector<std::string> names;
            for (size_t k = 0; k < ci->second.size(); ++k)
                names.push_back(mdCode(procDisplay(ci->second[k])));
            md.line("- **Static callers:** " + joinStrings(names, ", "));
        } else {
            md.line("- **Static callers:** none found (entry, externally "
                    "called, or reached indirectly)");
        }
    }
    md.line();
    md.line("**Signature**");
    md.line();
    md.line("```fortran");
    md.line(p.signature.empty() ? (kind + " " + p.name) : p.signature);
    md.line("```");
    md.line();
    if (p.isGeneric) {
        md.line("#### Generic targets");
        md.line();
        if (p.genericTargetIds.empty()) {
            md.line("No specific target procedure was resolved. Target "
                    "names: " +
                    joinStrings(p.genericTargetNames, ", ") + ".");
        } else {
            md.line("| Target | Kind | Source |");
            md.line("|---|---|---|");
            for (size_t k = 0; k < p.genericTargetIds.size(); ++k) {
                const Procedure& t = procs[p.genericTargetIds[k]];
                md.line("| " + mdCode(procDisplay(p.genericTargetIds[k])) +
                        " | " +
                        (t.kind == ProcFunction ? "function"
                                                : "subroutine") +
                        " | " + mdCode(location(t.fileId, t.line)) + " |");
            }
        }
        md.line();
    }
    md.line("#### Dummy arguments");
    md.line();
    if (p.argIds.empty()) {
        md.line("No parsed dummy arguments.");
    } else {
        md.line("| Name | Type | Dimensions | Intent | Attributes | Declaration |");
        md.line("|---|---|---|---|---|---|");
        for (size_t k = 0; k < p.argIds.size(); ++k) {
            const Variable& v = vars[p.argIds[k]];
            md.line("| " + mdCode(v.name) + " | " + mdCode(v.typeSpec) +
                    " | " + mdCode(v.dims) + " | " + mdCode(v.intent) + " | " +
                    mdCode(v.attrs) + " | " +
                    mdCode(location(v.fileId, v.line)) + " |");
        }
    }
    md.line();
    if (p.kind == ProcFunction && p.resultVarId >= 0) {
        const Variable& rv = vars[p.resultVarId];
        md.line("#### Function result");
        md.line();
        md.line("| Name | Type | Dimensions | Declaration |");
        md.line("|---|---|---|---|");
        md.line("| " + mdCode(rv.name) + " | " + mdCode(rv.typeSpec) + " | " +
                mdCode(rv.dims) + " | " +
                mdCode(location(rv.fileId, rv.line)) + " |");
        md.line();
    }

    std::set<int> own;
    for (size_t k = 0; k < p.varIds.size(); ++k) own.insert(p.varIds[k]);
    std::set<int> argSet(p.argIds.begin(), p.argIds.end());
    std::set<int> resultSet;
    if (p.resultVarId >= 0) resultSet.insert(p.resultVarId);

    std::map<int, std::map<int, int> > byVarLine;
    for (size_t k = 0; k < p.varUses.size(); ++k) {
        const VarUse& u = p.varUses[k];
        byVarLine[u.varId][u.line] |= u.access;
    }
    auto procUsesText = [&](int vid, size_t maxItems) -> std::string {
        if (byVarLine.find(vid) == byVarLine.end()) return "none";
        std::vector<std::string> pieces;
        const std::map<int, int>& lines = byVarLine[vid];
        for (std::map<int, int>::const_iterator li = lines.begin();
             li != lines.end(); ++li) {
            std::ostringstream os;
            os << li->first << "(" << accessWords(li->second) << ")";
            pieces.push_back(os.str());
        }
        if (maxItems > 0 && pieces.size() > maxItems) {
            size_t extra = pieces.size() - maxItems;
            pieces.resize(maxItems);
            pieces.push_back("+" + std::to_string(extra) + " more");
        }
        return joinStrings(pieces, ", ");
    };

    md.line("#### Local variables");
    md.line();
    bool anyLocal = false;
    for (size_t k = 0; k < p.varIds.size(); ++k) {
        int vid = p.varIds[k];
        if (argSet.find(vid) != argSet.end() ||
            resultSet.find(vid) != resultSet.end())
            continue;
        if (!anyLocal) {
            md.line("| Name | Kind | Type | Dimensions | Attributes | Intent | Save | Initializer | Declaration | Use sites (line(access)) |");
            md.line("|---|---|---|---|---|---|---|---|---|---|");
            anyLocal = true;
        }
        const Variable& v = vars[vid];
        std::string vkind = v.scopeKind == VarCommon
                                ? "COMMON /" + v.commonBlock + "/"
                                : "local";
        md.line("| " + mdCode(v.name) + " | " + mdText(vkind) + " | " +
                mdCode(v.typeSpec) + " | " + mdCode(v.dims) + " | " +
                mdCode(v.attrs) + " | " + mdCode(v.intent) + " | " +
                std::string(v.isSave ? "yes" : "no") + " | " +
                mdCode(v.hasInit ? v.initText : "") + " | " +
                mdCode(location(v.fileId, v.line)) + " | " +
                mdText(procUsesText(vid, 16)) + " |");
    }
    if (!anyLocal) md.line("No local variables were parsed.");
    md.line();

    md.line("#### Module, host and COMMON variables referenced");
    md.line();
    bool anyGlobal = false;
    std::map<int, std::set<int> > globalVarIds;
    for (size_t k = 0; k < p.varUses.size(); ++k) {
        if (own.find(p.varUses[k].varId) == own.end())
            globalVarIds[p.varUses[k].varId].insert(p.varUses[k].line);
    }
    if (!globalVarIds.empty()) {
        md.line("| Variable | Qualified name | Kind | Type | Declaration | Access in this procedure |");
        md.line("|---|---|---|---|---|---|");
        for (std::map<int, std::set<int> >::const_iterator gi =
                 globalVarIds.begin();
             gi != globalVarIds.end(); ++gi) {
            const Variable& v = vars[gi->first];
            std::string scope;
            if (v.scopeKind == VarModule) scope = "module variable";
            else if (v.scopeKind == VarCommon) scope = "COMMON member";
            else if (v.ownerProc >= 0)
                scope = "host/associated local variable";
            else scope = "variable";
            md.line("| " + mdCode(v.name) + " | " +
                    mdCode(varDisplay(gi->first)) + " | " + mdText(scope) +
                    " | " + mdCode(v.typeSpec) + " | " +
                    mdCode(location(v.fileId, v.line)) + " | " +
                    mdText(procUsesText(gi->first, 16)) + " |");
            anyGlobal = true;
        }
    }
    if (!anyGlobal)
        md.line("No module, host or COMMON variables are referenced by this procedure.");
    md.line();

    md.line("#### Calls and function references");
    md.line();
    if (p.calls.empty()) {
        md.line("No CALL statements or project function references were found.");
    } else {
        md.line("| Line | Form | Name as written | Arg count | Status | Resolved target(s) |");
        md.line("|---|---|---|---|---|---|");
        for (size_t k = 0; k < p.calls.size(); ++k) {
            const CallSite& c = p.calls[k];
            std::vector<std::string> targets;
            for (size_t t = 0; t < c.targets.size(); ++t)
                targets.push_back(mdCode(procDisplay(c.targets[t])));
            md.line("| " + std::to_string(c.line) + " | " +
                    (c.functionStyle ? "function ref" : "CALL") + " | " +
                    mdCode(c.sourceName) + " | " +
                    std::to_string(c.argCount) + " | " + mdText(c.status) +
                    " | " +
                    (targets.empty() ? mdText("-") : joinStrings(targets, ", ")) +
                    " |");
        }
    }
    md.line();
    md.line("#### I/O statements");
    md.line();
    if (p.ioSites.empty()) {
        md.line("No Fortran I/O statements were found.");
    } else {
        std::map<std::string, std::vector<int> > io;
        for (size_t k = 0; k < p.ioSites.size(); ++k)
            io[p.ioSites[k].kind].push_back(p.ioSites[k].line);
        for (std::map<std::string, std::vector<int> >::const_iterator it =
                 io.begin();
             it != io.end(); ++it) {
            std::vector<std::string> ls;
            for (size_t k = 0; k < it->second.size(); ++k)
                ls.push_back(std::to_string(it->second[k]));
            md.line("- " + mdCode(it->first) + " at line(s) " +
                    joinStrings(ls, ", "));
        }
    }
    md.line();
}

void Scanner::writeMdProcedures(OutFile& md) {
    md.line("## 5. Procedure interfaces");
    md.line();
    md.line("Every parsed procedure is listed. `R`, `W` and `arg` in variable "
            "use sites mean read, write and actual-argument use. A variable "
            "use marked `arg` may be modified by the callee; argument intent "
            "is not applied transitively here.");
    md.line();
    std::vector<int> reachable;
    std::vector<int> other;
    for (size_t i = 0; i < procs.size(); ++i) {
        if (procs[i].reachable) reachable.push_back(static_cast<int>(i));
        else other.push_back(static_cast<int>(i));
    }
    std::sort(reachable.begin(), reachable.end(),
              [&](int a, int b) {
                  if (procs[a].reachDepth != procs[b].reachDepth)
                      return procs[a].reachDepth < procs[b].reachDepth;
                  if (procs[a].kind != procs[b].kind)
                      return procs[a].kind < procs[b].kind;
                  return procs[a].lower < procs[b].lower;
              });
    std::sort(other.begin(), other.end(),
              [&](int a, int b) {
                  if (procs[a].kind != procs[b].kind)
                      return procs[a].kind < procs[b].kind;
                  return procs[a].lower < procs[b].lower;
              });
    if (reachable.empty()) {
        md.line("No procedure is reachable from the entry program.");
        md.line();
    }
    for (size_t k = 0; k < reachable.size(); ++k) {
        writeMdProcedure(md, reachable[k]);
        progress.advance(1);
    }
    if (!other.empty()) {
        md.line("### Procedures not reachable from the entry");
        md.line();
        md.line("These symbols were parsed because they appear in scanned "
                "source files, but no resolved static path from the entry "
                "program reaches them. They may be callbacks, dead code, "
                "interfaces used through procedure pointers, or code reached "
                "through macros/other executables.");
        md.line();
        for (size_t k = 0; k < other.size(); ++k) {
            writeMdProcedure(md, other[k]);
            progress.advance(1);
        }
    }
}

void Scanner::writeMdVariables(OutFile& md) {
    md.line("## 6. Variable index");
    md.line();
    md.line("Module variables are persistent by definition. COMMON members "
            "are shared across the procedures that declare them. Dummy "
            "arguments and function results are listed with their owning "
            "procedure; they are not automatically persistent.");
    md.line();
    md.line("### 6.1 Module variables");
    md.line();
    bool anyModuleVar = false;
    for (size_t mi = 0; mi < modules.size(); ++mi) {
        const ModuleUnit& mod = modules[mi];
        for (size_t k = 0; k < mod.varIds.size(); ++k) {
            if (!anyModuleVar) {
                md.line("| Module | Variable | Type | Dimensions | Declaration | Visibility | Readers | Writers | Passed as argument |");
                md.line("|---|---|---|---|---|---|---|---|---|");
                anyModuleVar = true;
            }
            const Variable& v = vars[mod.varIds[k]];
            md.line("| " + mdCode(mod.name) + " | " + mdCode(v.name) + " | " +
                    mdCode(v.typeSpec) + " | " + mdCode(v.dims) + " | " +
                    mdCode(location(v.fileId, v.line)) + " | " +
                    std::string(v.isPublic ? "public" : "private") + " | " +
                    mdText(siteList(mod.varIds[k], 1, false, 12)) + " | " +
                    mdText(siteList(mod.varIds[k], 2, false, 12)) + " | " +
                    mdText(siteList(mod.varIds[k], 4, false, 12)) + " |");
        }
    }
    if (!anyModuleVar) {
        md.line("No module variables were found.");
        md.line();
    }

    md.line("### 6.2 COMMON member groups");
    md.line();
    std::map<std::pair<std::string, std::string>, std::vector<int> >
        commonGroups;
    for (size_t vi = 0; vi < vars.size(); ++vi) {
        const Variable& v = vars[vi];
        if (v.scopeKind != VarCommon) continue;
        commonGroups[std::make_pair(v.commonBlock, v.lower)].push_back(
            static_cast<int>(vi));
    }
    if (commonGroups.empty()) {
        md.line("No COMMON variables were found.");
        md.line();
    } else {
        md.line("Declarations are shown per procedure. Fortran COMMON "
                "storage is shared between all procedures that name the same "
                "block and member; the use sites below aggregate every "
                "parsed declaration for that member.");
        md.line();
        md.line("| Block | Member | Declarations (file:line) | Types seen | Readers | Writers | Passed as argument |");
        md.line("|---|---|---|---|---|---|---|");
        for (std::map<std::pair<std::string, std::string>,
                      std::vector<int> >::const_iterator gi =
                 commonGroups.begin();
             gi != commonGroups.end(); ++gi) {
            std::set<std::string> decls;
            std::set<std::string> ts;
            for (size_t k = 0; k < gi->second.size(); ++k) {
                const Variable& v = vars[gi->second[k]];
                decls.insert(procDisplay(v.ownerProc) + " @ " +
                             location(v.fileId, v.line));
                ts.insert(v.typeSpec.empty() ? "(unknown)" : v.typeSpec);
            }
            std::vector<std::string> declList(decls.begin(), decls.end());
            std::vector<std::string> typeList(ts.begin(), ts.end());
            md.line("| " + mdCode(gi->first.first) + " | " +
                    mdCode(gi->first.second) + " | " +
                    mdText(joinStrings(declList, "; ")) + " | " +
                    mdText(joinStrings(typeList, "; ")) + " | " +
                    mdText(groupedSiteList(gi->second, 1, false, 12)) + " | " +
                    mdText(groupedSiteList(gi->second, 2, false, 12)) + " | " +
                    mdText(groupedSiteList(gi->second, 4, false, 12)) + " |");
        }
        md.line();
    }

    md.line("### 6.3 Local, dummy-argument and result variables");
    md.line();
    std::vector<int> localIds;
    for (size_t vi = 0; vi < vars.size(); ++vi) {
        int sc = vars[vi].scopeKind;
        if (sc == VarModule || sc == VarCommon) continue;
        localIds.push_back(static_cast<int>(vi));
    }
    std::sort(localIds.begin(), localIds.end(),
              [&](int a, int b) {
                  if (vars[a].lower != vars[b].lower)
                      return vars[a].lower < vars[b].lower;
                  if (vars[a].ownerProc != vars[b].ownerProc)
                      return vars[a].ownerProc < vars[b].ownerProc;
                  return a < b;
              });
    if (localIds.empty()) {
        md.line("No local, dummy or result variables were found.");
    } else {
        md.line("| Name | Kind | Owner | Type | Dimensions | Intent | Attributes | Declaration | Use sites (all procedures) |");
        md.line("|---|---|---|---|---|---|---|---|---|");
        for (size_t k = 0; k < localIds.size(); ++k) {
            const Variable& v = vars[localIds[k]];
            std::string kind;
            if (v.scopeKind == VarArg) kind = "dummy argument";
            else if (v.scopeKind == VarResult) kind = "function result";
            else kind = "local";
            std::string owner = "-";
            if (v.ownerProc >= 0 && procPtr(v.ownerProc))
                owner = procDisplay(v.ownerProc);
            md.line("| " + mdCode(v.name) + " | " + mdText(kind) + " | " +
                    mdText(owner) + " | " + mdCode(v.typeSpec) + " | " +
                    mdCode(v.dims) + " | " + mdCode(v.intent) + " | " +
                    mdCode(v.attrs) + " | " +
                    mdCode(location(v.fileId, v.line)) + " | " +
                    mdText(siteList(localIds[k], 7, false, 8)) + " |");
        }
    }
    md.line();
}

void Scanner::writeMdCheckpoint(OutFile& md) {
    md.line("## 7. Checkpoint-oriented state inventory");
    md.line();
    md.line("This section is a source-level checklist, not a claim of "
            "completeness. A checkpoint/restart implementation must also "
            "restore time-stepping control state and any state held outside "
            "the scanned source (libraries, allocatable components reached "
            "through pointers, external modules).");
    md.line();
    md.line("### 7.1 Candidate persistent state");
    md.line();
    md.line("Candidates are module variables, COMMON members, local "
            "variables with the SAVE attribute (including initialized locals, "
            "which Fortran makes implicitly SAVE), and program-scope "
            "variables. Dummy arguments, function results and automatic "
            "locals are excluded. `arg` means the variable is passed to some "
            "call and may be modified by the callee; `unresolved` calls are "
            "listed in section 8.");
    md.line();
    struct StateRow {
        std::string state;
        std::string kind;
        std::string owner;
        std::string type;
        std::string decl;
        std::string reachWrites;
        std::string allWrites;
        std::string passed;
    };
    std::vector<StateRow> rows;
    for (size_t vi = 0; vi < vars.size(); ++vi) {
        const Variable& v = vars[vi];
        if (v.scopeKind == VarModule && !v.isParameter) {
            StateRow r;
            r.state = varDisplay(static_cast<int>(vi));
            r.kind = "module variable";
            r.owner = (v.ownerModule >= 0 && modulePtr(v.ownerModule))
                          ? modulePtr(v.ownerModule)->name
                          : std::string("-");
            r.type = v.typeSpec;
            r.decl = location(v.fileId, v.line);
            r.reachWrites = siteList(static_cast<int>(vi), 2, true, 12);
            r.allWrites = siteList(static_cast<int>(vi), 2, false, 12);
            r.passed = siteList(static_cast<int>(vi), 4, true, 12);
            rows.push_back(r);
        } else if (v.scopeKind == VarLocal &&
                   isPersistentCandidate(static_cast<int>(vi))) {
            StateRow r;
            r.state = varDisplay(static_cast<int>(vi));
            r.kind = (v.ownerProc >= 0 && procPtr(v.ownerProc) &&
                      procPtr(v.ownerProc)->kind == ProcProgram)
                         ? "program-scope variable"
                         : "SAVE local variable";
            r.owner = (v.ownerProc >= 0 && procPtr(v.ownerProc))
                          ? procDisplay(v.ownerProc)
                          : std::string("-");
            r.type = v.typeSpec;
            r.decl = location(v.fileId, v.line);
            r.reachWrites = siteList(static_cast<int>(vi), 2, true, 12);
            r.allWrites = siteList(static_cast<int>(vi), 2, false, 12);
            r.passed = siteList(static_cast<int>(vi), 4, true, 12);
            rows.push_back(r);
        }
    }
    std::map<std::pair<std::string, std::string>, std::vector<int> >
        commonGroups;
    for (size_t vi = 0; vi < vars.size(); ++vi) {
        if (vars[vi].scopeKind != VarCommon) continue;
        commonGroups[std::make_pair(vars[vi].commonBlock, vars[vi].lower)]
            .push_back(static_cast<int>(vi));
    }
    for (std::map<std::pair<std::string, std::string>,
                  std::vector<int> >::const_iterator gi =
             commonGroups.begin();
         gi != commonGroups.end(); ++gi) {
        StateRow r;
        r.state = "common/" + gi->first.first + "/" + gi->first.second;
        r.kind = "COMMON member";
        r.owner = "-";
        std::set<std::string> ts;
        for (size_t k = 0; k < gi->second.size(); ++k) {
            if (!vars[gi->second[k]].typeSpec.empty())
                ts.insert(vars[gi->second[k]].typeSpec);
        }
        std::vector<std::string> tlist(ts.begin(), ts.end());
        r.type = tlist.empty() ? "(unknown)" : joinStrings(tlist, "; ");
        std::set<std::string> decls;
        for (size_t k = 0; k < gi->second.size(); ++k) {
            const Variable& v = vars[gi->second[k]];
            decls.insert(location(v.fileId, v.line));
        }
        std::vector<std::string> dl(decls.begin(), decls.end());
        r.decl = joinStrings(dl, ", ");
        r.reachWrites = groupedSiteList(gi->second, 2, true, 12);
        r.allWrites = groupedSiteList(gi->second, 2, false, 12);
        r.passed = groupedSiteList(gi->second, 4, true, 12);
        rows.push_back(r);
    }
    std::sort(rows.begin(), rows.end(),
              [](const StateRow& a, const StateRow& b) {
                  if (a.state != b.state) return a.state < b.state;
                  return a.kind < b.kind;
              });
    if (rows.empty()) {
        md.line("No persistent candidate variables were identified.");
    } else {
        md.line("| State | Kind | Owner | Type | Declaration | Writes in reachable routines | All writes | Passed as argument |");
        md.line("|---|---|---|---|---|---|---|---|");
        for (size_t k = 0; k < rows.size(); ++k) {
            md.line("| " + mdCode(rows[k].state) + " | " +
                    mdText(rows[k].kind) + " | " + mdText(rows[k].owner) +
                    " | " + mdCode(rows[k].type) + " | " +
                    mdCode(rows[k].decl) + " | " +
                    mdText(rows[k].reachWrites) + " | " +
                    mdText(rows[k].allWrites) + " | " +
                    mdText(rows[k].passed) + " |");
        }
    }
    md.line();

    md.line("### 7.2 Name-pattern hints for time and iteration state");
    md.line();
    md.line("These rows are found by broad, case-insensitive token matching "
            "in variable names. They are hints only: a hit is not proof that "
            "the variable belongs in a checkpoint, and a miss is not proof "
            "that it does not. Inspect the declaration and reference sites.");
    md.line();
    std::vector<std::string> hints;
    hints.push_back("time");
    hints.push_back("dt");
    hints.push_back("step");
    hints.push_back("nstep");
    hints.push_back("iter");
    hints.push_back("iteration");
    hints.push_back("subit");
    hints.push_back("subiter");
    hints.push_back("cfl");
    hints.push_back("resid");
    hints.push_back("residual");
    hints.push_back("norm");
    hints.push_back("norm2");
    hints.push_back("ncycle");
    hints.push_back("cycle");
    hints.push_back("clock");
    hints.push_back("checkpoint");
    hints.push_back("restart");
    hints.push_back("ckp");
    hints.push_back("output");
    hints.push_back("count");
    hints.push_back("niter");
    hints.push_back("nsubit");
    hints.push_back("ntime");
    hints.push_back("tlevel");
    hints.push_back("steady");
    hints.push_back("unsteady");
    auto hasHint = [&](const std::string& name) -> bool {
        std::string n = lowerAscii(name);
        if (n == "t" || n == "tt") return true;
        for (size_t hi = 0; hi < hints.size(); ++hi) {
            const std::string& tok = hints[hi];
            size_t pos = 0;
            while ((pos = n.find(tok, pos)) != std::string::npos) {
                bool leftOk = pos == 0 ||
                              !std::isalnum(static_cast<unsigned char>(
                                  n[pos - 1]));
                size_t end = pos + tok.size();
                bool rightOk =
                    end == n.size() ||
                    !std::isalnum(static_cast<unsigned char>(n[end]));
                if (leftOk && rightOk) return true;
                pos += tok.size();
            }
        }
        return false;
    };
    bool anyHint = false;
    std::vector<int> hintIds;
    for (size_t vi = 0; vi < vars.size(); ++vi) {
        if (vars[vi].isParameter) continue;
        if (hasHint(vars[vi].name)) hintIds.push_back(static_cast<int>(vi));
    }
    std::sort(hintIds.begin(), hintIds.end(),
              [&](int a, int b) {
                  if (vars[a].lower != vars[b].lower)
                      return vars[a].lower < vars[b].lower;
                  return a < b;
              });
    for (size_t k = 0; k < hintIds.size(); ++k) {
        int vid = hintIds[k];
        const Variable& v = vars[vid];
        if (!anyHint) {
            md.line("| Variable | Scope/Owner | Type | Declaration | Reachable writes | Reachable reads |");
            md.line("|---|---|---|---|---|---|");
            anyHint = true;
        }
        std::string owner = varDisplay(vid);
        md.line("| " + mdCode(v.name) + " | " + mdCode(owner) + " | " +
                mdCode(v.typeSpec) + " | " +
                mdCode(location(v.fileId, v.line)) + " | " +
                mdText(siteList(vid, 2, true, 8)) + " | " +
                mdText(siteList(vid, 1, true, 8)) + " |");
    }
    if (!anyHint) md.line("No variable names matched the heuristic list.");
    md.line();

    md.line("### 7.3 I/O and file/checkpoint-related call sites");
    md.line();
    md.line("Fortran I/O statements in reachable procedures:");
    md.line();
    bool anyIo = false;
    for (size_t pi = 0; pi < procs.size(); ++pi) {
        const Procedure& p = procs[pi];
        if (!p.reachable || p.ioSites.empty()) continue;
        std::map<std::string, std::vector<int> > io;
        for (size_t k = 0; k < p.ioSites.size(); ++k)
            io[p.ioSites[k].kind].push_back(p.ioSites[k].line);
        std::vector<std::string> parts;
        for (std::map<std::string, std::vector<int> >::const_iterator it =
                 io.begin();
             it != io.end(); ++it) {
            std::vector<std::string> lines;
            for (size_t k = 0; k < it->second.size(); ++k)
                lines.push_back(std::to_string(it->second[k]));
            parts.push_back(it->first + " at " + joinStrings(lines, ","));
        }
        md.line("- " + mdCode(procDisplay(static_cast<int>(pi))) + ": " +
                joinStrings(parts, "; "));
        anyIo = true;
    }
    if (!anyIo) md.line("None.");
    md.line();
    md.line("Calls whose names contain checkpoint/restart/file/output-like "
            "terms (reachable procedures, static name match):");
    md.line();
    bool anyLike = false;
    static const char* fileLike[] = {
        "checkpoint", "restart", "ckp", "writedata", "readdata",
        "writefile", "readfile", "output", "dump", "savefile", NULL};
    for (size_t pi = 0; pi < procs.size(); ++pi) {
        const Procedure& p = procs[pi];
        if (!p.reachable) continue;
        for (size_t ci = 0; ci < p.calls.size(); ++ci) {
            const CallSite& c = p.calls[ci];
            bool match = false;
            for (int t = 0; fileLike[t]; ++t)
                if (c.nameLower.find(fileLike[t]) != std::string::npos)
                    match = true;
            if (!match) continue;
            if (!anyLike) {
                md.line("| Caller | Call as written | Line | Status |");
                md.line("|---|---|---|---|");
                anyLike = true;
            }
            md.line("| " + mdCode(procDisplay(static_cast<int>(pi))) + " | " +
                    mdCode(c.sourceName) + " | " +
                    std::to_string(c.line) + " | " + mdText(c.status) +
                    " |");
        }
    }
    if (!anyLike) md.line("None.");
    md.line();
    md.line("The first list is syntactic (Fortran READ/WRITE/OPEN/etc.). "
            "The second is a name heuristic and does not prove that a call "
            "performs file I/O.");
    md.line();
}

void Scanner::writeMdDiagnostics(OutFile& md) {
    md.line("## 8. Diagnostics and unresolved references");
    md.line();
    md.line("### 8.1 Parser diagnostics");
    md.line();
    if (diagnostics.empty()) {
        md.line("No parser diagnostics were produced.");
    } else {
        md.line("| Location | Message |");
        md.line("|---|---|");
        for (size_t i = 0; i < diagnostics.size(); ++i) {
            const Diagnostic& d = diagnostics[i];
            md.line("| " +
                    mdCode(d.file.empty()
                               ? std::string("-")
                               : (d.line > 0
                                      ? d.file + ":" + std::to_string(d.line)
                                      : d.file)) +
                    " | " + mdText(d.message) + " |");
        }
    }
    md.line();
    md.line("### 8.2 Unresolved, indirect, type-bound and ambiguous calls");
    md.line();
    md.line("A call listed as `unresolved` has no visible project procedure "
            "and is not recognised as a Fortran intrinsic. It may come from "
            "an external library, an unmodelled/abstract interface, "
            "a compiler-generated module, or a typo. `indirect` calls go "
            "through a local variable or dummy procedure pointer; `type-bound` "
            "calls go through derived-type components. `ambiguous` calls "
            "match multiple public project procedures.");
    md.line();
    struct CallGroup {
        std::string name;
        std::string status;
        std::set<std::string> targets;
        std::set<std::string> callers;
    };
    std::map<std::string, CallGroup> groups;
    for (size_t pi = 0; pi < procs.size(); ++pi) {
        const Procedure& p = procs[pi];
        for (size_t ci = 0; ci < p.calls.size(); ++ci) {
            const CallSite& c = p.calls[ci];
            bool interesting = c.status == "unresolved" ||
                               c.status == "indirect" ||
                               c.status == "type-bound" ||
                               c.status == "ambiguous";
            if (!interesting) continue;
            std::string key = c.nameLower + "|" + c.status;
            CallGroup& g = groups[key];
            if (g.name.empty()) {
                g.name = c.sourceName;
                g.status = c.status;
            }
            for (size_t t = 0; t < c.targets.size(); ++t)
                g.targets.insert(procDisplay(c.targets[t]));
            g.callers.insert(procDisplay(static_cast<int>(pi)) + ":" +
                             std::to_string(c.line));
        }
    }
    if (groups.empty()) {
        md.line("None.");
    } else {
        md.line("| Call as written | Status | Possible targets | Callers (procedure:line) |");
        md.line("|---|---|---|---|");
        for (std::map<std::string, CallGroup>::const_iterator gi =
                 groups.begin();
             gi != groups.end(); ++gi) {
            std::vector<std::string> callers(gi->second.callers.begin(),
                                             gi->second.callers.end());
            if (callers.size() > 16) {
                size_t extra = callers.size() - 16;
                callers.resize(16);
                callers.push_back("+" + std::to_string(extra) + " more");
            }
            std::vector<std::string> targets(gi->second.targets.begin(),
                                             gi->second.targets.end());
            md.line("| " + mdCode(gi->second.name) + " | " +
                    mdText(gi->second.status) + " | " +
                    (targets.empty() ? mdText("-")
                                     : mdText(joinStrings(targets, "; "))) +
                    " | " + mdText(joinStrings(callers, ", ")) + " |");
        }
    }
    md.line();
    md.line("Unresolved and indirect callees are not traversed, so their "
            "side effects on the variables listed above are not visible to "
            "this static analysis.");
    md.line();
}

// ---------------------------------------------------------------------------
// JSON report
// ---------------------------------------------------------------------------

bool Scanner::writeJsonReport(const std::string& path) {
    OutFile json;
    if (!json.open(path, false)) {
        std::cerr << "error: cannot open JSON report for writing: " << path
                  << "\n";
        return false;
    }
    std::string s;
    auto str = [&](const std::string& x) -> std::string {
        return "\"" + jsonEscape(x) + "\"";
    };
    auto boolStr = [](bool b) -> std::string { return b ? "true" : "false"; };
    auto maybeInt = [](int x) -> std::string {
        if (x < 0) return "null";
        return std::to_string(x);
    };

    json.line("{");
    json.line("  \"tool\": \"forscan\",");
    json.line("  \"version\": " + str(kVersion) + ",");
    json.line("  \"source_root\": " + str(opt.inputDir) + ",");
    json.line("  \"entry_file\": " +
              str(entryFileId >= 0 ? files[entryFileId].display
                                   : std::string()) +
              ",");
    json.line("  \"entry_program\": " +
              str(entryProcId >= 0 ? procs[entryProcId].name : std::string()) +
              ",");
    json.line("  \"counts\": {");
    json.line("    \"files\": " + std::to_string(files.size()) + ",");
    json.line("    \"modules\": " + std::to_string(modules.size()) + ",");
    json.line("    \"types\": " + std::to_string(types.size()) + ",");
    json.line("    \"procedures\": " + std::to_string(procs.size()) + ",");
    json.line("    \"variables\": " + std::to_string(vars.size()) + ",");
    int rc = 0;
    for (size_t i = 0; i < procs.size(); ++i)
        if (procs[i].reachable) ++rc;
    json.line("    \"reachable_procedures\": " + std::to_string(rc) + ",");
    json.line("    \"interface_blocks_skipped\": " +
              std::to_string(countInterfacesSkipped) + ",");
    json.line("    \"preprocessor_lines_skipped\": " +
              std::to_string(countPreprocessorLines) + ",");
    json.line("    \"diagnostics\": " + std::to_string(diagnostics.size()));
    json.line("  },");

    json.line("  \"files\": [");
    for (size_t i = 0; i < files.size(); ++i) {
        json.line("    {");
        json.line("      \"path\": " + str(files[i].display) + ",");
        json.line("      \"fixed_form\": " + boolStr(files[i].fixed) + ",");
        json.line("      \"entry\": " + boolStr(files[i].isEntry) + ",");
        json.line("      \"included\": " + boolStr(files[i].isIncluded) + ",");
        json.line("      \"include_files\": [");
        for (size_t k = 0; k < files[i].includePaths.size(); ++k) {
            json.write("        " + str(files[i].includePaths[k]));
            if (k + 1 < files[i].includePaths.size()) json.write(",");
            json.line();
        }
        json.line("      ]");
        json.write("    }");
        if (i + 1 < files.size()) json.write(",");
        json.line();
    }
    json.line("  ],");

    json.line("  \"modules\": [");
    for (size_t i = 0; i < modules.size(); ++i) {
        const ModuleUnit& m = modules[i];
        json.line("    {");
        json.line("      \"index\": " + std::to_string(i) + ",");
        json.line("      \"name\": " + str(m.name) + ",");
        json.line("      \"file\": " +
                  str(m.fileId >= 0 ? files[m.fileId].display
                                     : std::string()) +
                  ",");
        json.line("      \"line\": " + std::to_string(m.line) + ",");
        json.line("      \"default_private\": " +
                  boolStr(m.defaultPrivate) + ",");
        json.line("      \"uses\": [");
        for (size_t k = 0; k < m.uses.size(); ++k) {
            json.line("        {\"module\": " + str(m.uses[k].moduleName) +
                      ", \"only\": " + boolStr(m.uses[k].only) +
                      ", \"intrinsic\": " +
                      boolStr(m.uses[k].intrinsicModule) +
                      ", \"line\": " + std::to_string(m.uses[k].line) +
                      ", \"items\": [");
            for (size_t q = 0; q < m.uses[k].items.size(); ++q) {
                json.write("          [" + str(m.uses[k].items[q].first) +
                           ", " + str(m.uses[k].items[q].second) + "]");
                if (q + 1 < m.uses[k].items.size()) json.write(",");
                json.line();
            }
            json.write("        ]}");
            if (k + 1 < m.uses.size()) json.write(",");
            json.line();
        }
        json.line("      ],");
        json.line("      \"public_names\": [");
        {
            size_t q = 0;
            for (std::set<std::string>::const_iterator it =
                     m.publicNames.begin();
                 it != m.publicNames.end(); ++it, ++q) {
                json.write("        " + str(*it));
                if (q + 1 < m.publicNames.size()) json.write(",");
                json.line();
            }
        }
        json.line("      ],");
        json.line("      \"private_names\": [");
        {
            size_t q = 0;
            for (std::set<std::string>::const_iterator it =
                     m.privateNames.begin();
                 it != m.privateNames.end(); ++it, ++q) {
                json.write("        " + str(*it));
                if (q + 1 < m.privateNames.size()) json.write(",");
                json.line();
            }
        }
        json.line("      ],");
        json.line("      \"variable_ids\": [");
        for (size_t k = 0; k < m.varIds.size(); ++k) {
            json.write("        " + std::to_string(m.varIds[k]));
            if (k + 1 < m.varIds.size()) json.write(",");
            json.line();
        }
        json.line("      ],");
        json.line("      \"procedure_ids\": [");
        for (size_t k = 0; k < m.procIds.size(); ++k) {
            json.write("        " + std::to_string(m.procIds[k]));
            if (k + 1 < m.procIds.size()) json.write(",");
            json.line();
        }
        json.line("      ],");
        json.line("      \"type_ids\": [");
        for (size_t k = 0; k < m.typeIds.size(); ++k) {
            json.write("        " + std::to_string(m.typeIds[k]));
            if (k + 1 < m.typeIds.size()) json.write(",");
            json.line();
        }
        json.line("      ]");
        json.write("    }");
        if (i + 1 < modules.size()) json.write(",");
        json.line();
    }
    json.line("  ],");

    json.line("  \"types\": [");
    for (size_t i = 0; i < types.size(); ++i) {
        const TypeDef& t = types[i];
        json.line("    {");
        json.line("      \"index\": " + std::to_string(i) + ",");
        json.line("      \"name\": " + str(t.name) + ",");
        json.line("      \"owner_module\": " + maybeInt(t.ownerModule) + ",");
        json.line("      \"owner_procedure\": " + maybeInt(t.ownerProc) + ",");
        json.line("      \"public\": " + boolStr(t.isPublic) + ",");
        json.line("      \"file\": " +
                  str(t.fileId >= 0 ? files[t.fileId].display
                                     : std::string()) +
                  ",");
        json.line("      \"line\": " + std::to_string(t.line) + ",");
        json.line("      \"components\": [");
        for (size_t k = 0; k < t.components.size(); ++k) {
            const Component& c = t.components[k];
            json.line("        {\"name\": " + str(c.name) + ", \"type\": " +
                      str(c.typeSpec) + ", \"dimensions\": " +
                      str(c.dims) + ", \"attributes\": " + str(c.attrs) +
                      ", \"intent\": " + str(c.intent) +
                      ", \"initializer\": " +
                      str(c.hasInit ? c.initText : std::string()) +
                      ", \"line\": " + std::to_string(c.line) + "}");
            if (k + 1 < t.components.size()) json.write(",");
            json.line();
        }
        json.line("      ]");
        json.write("    }");
        if (i + 1 < types.size()) json.write(",");
        json.line();
    }
    json.line("  ],");

    json.line("  \"procedures\": [");
    for (size_t i = 0; i < procs.size(); ++i) {
        const Procedure& p = procs[i];
        std::string kind = p.kind == ProcProgram
                               ? "program"
                               : (p.kind == ProcFunction ? "function"
                                                         : "subroutine");
        json.line("    {");
        json.line("      \"id\": " + std::to_string(p.id) + ",");
        json.line("      \"kind\": " + str(kind) + ",");
        json.line("      \"name\": " + str(p.name) + ",");
        json.line("      \"module\": " +
                  (p.hostModule >= 0
                       ? str(modulePtr(p.hostModule)
                                 ? modulePtr(p.hostModule)->name
                                 : std::string())
                       : std::string("null")) +
                  ",");
        json.line("      \"host_procedure\": " + maybeInt(p.parentProc) + ",");
        json.line("      \"file\": " +
                  str(p.fileId >= 0 ? files[p.fileId].display
                                     : std::string()) +
                  ",");
        json.line("      \"line\": " + std::to_string(p.line) + ",");
        json.line("      \"end_line\": " + std::to_string(p.endLine) + ",");
        json.line("      \"signature\": " + str(p.signature) + ",");
        json.line("      \"return_type\": " + str(p.returnType) + ",");
        json.line("      \"result_name\": " + str(p.resultName) + ",");
        json.line("      \"public\": " + boolStr(p.isPublic) + ",");
        json.line("      \"interface\": " + boolStr(p.isInterface) + ",");
        json.line("      \"generic\": " + boolStr(p.isGeneric) + ",");
        json.line("      \"recursive\": " + boolStr(p.recursive) + ",");
        json.line("      \"pure\": " + boolStr(p.pure) + ",");
        json.line("      \"elemental\": " + boolStr(p.elemental) + ",");
        json.line("      \"reachable\": " + boolStr(p.reachable) + ",");
        json.line("      \"depth\": " + std::to_string(p.reachDepth) + ",");
        json.line("      \"argument_ids\": [");
        for (size_t k = 0; k < p.argIds.size(); ++k) {
            json.write("        " + std::to_string(p.argIds[k]));
            if (k + 1 < p.argIds.size()) json.write(",");
            json.line();
        }
        json.line("      ],");
        json.line("      \"generic_target_ids\": [");
        for (size_t k = 0; k < p.genericTargetIds.size(); ++k) {
            json.write("        " +
                       std::to_string(p.genericTargetIds[k]));
            if (k + 1 < p.genericTargetIds.size()) json.write(",");
            json.line();
        }
        json.line("      ],");
        json.line("      \"calls\": [");
        for (size_t k = 0; k < p.calls.size(); ++k) {
            const CallSite& c = p.calls[k];
            json.line("        {\"line\": " + std::to_string(c.line) +
                      ", \"form\": " +
                      str(c.functionStyle ? "function" : "call") +
                      ", \"name\": " + str(c.sourceName) + ", \"arg_count\": " +
                      std::to_string(c.argCount) + ", \"status\": " +
                      str(c.status) + ", \"target_ids\": [");
            for (size_t t = 0; t < c.targets.size(); ++t) {
                json.write("          " + std::to_string(c.targets[t]));
                if (t + 1 < c.targets.size()) json.write(",");
                json.line();
            }
            json.write("        ]}");
            if (k + 1 < p.calls.size()) json.write(",");
            json.line();
        }
        json.line("      ],");
        json.line("      \"io_sites\": [");
        for (size_t k = 0; k < p.ioSites.size(); ++k) {
            json.write("        {\"kind\": " + str(p.ioSites[k].kind) +
                       ", \"line\": " + std::to_string(p.ioSites[k].line) +
                       "}");
            if (k + 1 < p.ioSites.size()) json.write(",");
            json.line();
        }
        json.line("      ],");
        json.line("      \"variable_uses\": [");
        for (size_t k = 0; k < p.varUses.size(); ++k) {
            const VarUse& u = p.varUses[k];
            json.line("        {\"variable_id\": " + std::to_string(u.varId) +
                      ", \"variable\": " + str(varDisplay(u.varId)) +
                      ", \"local_name\": " + str(u.localName) +
                      ", \"line\": " + std::to_string(u.line) +
                      ", \"access\": " + str(accessWords(u.access)) + "}");
            if (k + 1 < p.varUses.size()) json.write(",");
            json.line();
        }
        json.line("      ]");
        json.write("    }");
        if (i + 1 < procs.size()) json.write(",");
        json.line();
    }
    json.line("  ],");

    json.line("  \"variables\": [");
    for (size_t i = 0; i < vars.size(); ++i) {
        const Variable& v = vars[i];
        const char* scope = "local";
        switch (v.scopeKind) {
            case VarModule: scope = "module"; break;
            case VarLocal: scope = "local"; break;
            case VarArg: scope = "argument"; break;
            case VarResult: scope = "result"; break;
            case VarCommon: scope = "common"; break;
            case VarComponent: scope = "component"; break;
            default: break;
        }
        json.line("    {");
        json.line("      \"id\": " + std::to_string(i) + ",");
        json.line("      \"name\": " + str(v.name) + ",");
        json.line("      \"scope\": " + str(scope) + ",");
        json.line("      \"owner_module\": " + maybeInt(v.ownerModule) + ",");
        json.line("      \"owner_procedure\": " + maybeInt(v.ownerProc) + ",");
        json.line("      \"type\": " + str(v.typeSpec) + ",");
        json.line("      \"dimensions\": " + str(v.dims) + ",");
        json.line("      \"attributes\": " + str(v.attrs) + ",");
        json.line("      \"intent\": " + str(v.intent) + ",");
        json.line("      \"initializer\": " +
                  str(v.hasInit ? v.initText : std::string()) + ",");
        json.line("      \"public\": " + boolStr(v.isPublic) + ",");
        json.line("      \"save\": " + boolStr(v.isSave) + ",");
        json.line("      \"pointer\": " + boolStr(v.isPointer) + ",");
        json.line("      \"allocatable\": " + boolStr(v.isAllocatable) + ",");
        json.line("      \"parameter\": " + boolStr(v.isParameter) + ",");
        json.line("      \"common\": " + boolStr(v.isCommon) + ",");
        json.line("      \"common_block\": " + str(v.commonBlock) + ",");
        json.line("      \"file\": " +
                  str(v.fileId >= 0 ? files[v.fileId].display
                                     : std::string()) +
                  ",");
        json.line("      \"line\": " + std::to_string(v.line) + ",");
        json.line("      \"uses\": [");
        for (size_t k = 0; k < v.uses.size(); ++k) {
            const VarUse& u = v.uses[k];
            json.line("        {\"procedure_id\": " +
                      std::to_string(u.procId) + ", \"line\": " +
                      std::to_string(u.line) + ", \"access\": " +
                      str(accessWords(u.access)) + "}");
            if (k + 1 < v.uses.size()) json.write(",");
            json.line();
        }
        json.line("      ]");
        json.write("    }");
        if (i + 1 < vars.size()) json.write(",");
        json.line();
    }
    json.line("  ],");

    json.line("  \"diagnostics\": [");
    for (size_t i = 0; i < diagnostics.size(); ++i) {
        const Diagnostic& d = diagnostics[i];
        json.line("    {\"message\": " + str(d.message) + ", \"file\": " +
                  str(d.file) + ", \"line\": " + std::to_string(d.line) +
                  "}");
        if (i + 1 < diagnostics.size()) json.write(",");
        json.line();
    }
    json.line("  ]");
    json.line("}");
    bool ok = json.good();
    json.close();
    return ok;
}

static void printUsage() {
    std::cout
        << "forscan " << kVersion
        << " - static Fortran interface/variable scanner\n\n"
        << "Usage:\n"
        << "  forscan --input <source-dir> [--entry <main.f90>]\n"
        << "          [--output <output-dir>]\n"
        << "  forscan <source-dir> [output-dir] [--entry <main.f90>]\n\n"
        << "Options:\n"
        << "  -i, --input DIR    Root directory containing the Fortran project.\n"
        << "  -e, --entry FILE   Entry file (default: main.f90). May be a\n"
        << "                     filename or a path relative to --input.\n"
        << "  -o, --output DIR   Output directory (default: forscan_output).\n"
        << "  -I, --include-dir DIR\n"
        << "                     Extra INCLUDE/#include search directory\n"
        << "                     (may be repeated).\n"
        << "      --max-md-lines N\n"
        << "                     Maximum lines per numbered Markdown file\n"
        << "                     (default: 10000, minimum: 100).\n"
        << "      --help         Show this help.\n"
        << "      --version      Show the version.\n\n"
        << "Markdown output is numbered 0001.md, 0002.md, ... and each\n"
        << "file is limited to --max-md-lines lines.\n\n"
        << "The report is local-only and contains no network functionality.\n";
}

static int runFromArgs(const std::vector<std::string>& args) {
    Options opt;
    std::vector<std::string> positional;
    for (size_t i = 0; i < args.size(); ++i) {
        const std::string& a = args[i];
        if (a == "--help" || a == "-h" || a == "/?") {
            printUsage();
            return 0;
        }
        if (a == "--version") {
            std::cout << "forscan " << kVersion << "\n";
            return 0;
        }
        if (a == "--input" || a == "-i") {
            if (i + 1 >= args.size()) {
                std::cerr << "error: --input requires a directory\n";
                return 2;
            }
            opt.inputDir = args[++i];
            continue;
        }
        if (a == "--entry" || a == "-e") {
            if (i + 1 >= args.size()) {
                std::cerr << "error: --entry requires a filename\n";
                return 2;
            }
            opt.entry = args[++i];
            continue;
        }
        if (a == "--output" || a == "-o") {
            if (i + 1 >= args.size()) {
                std::cerr << "error: --output requires a directory\n";
                return 2;
            }
            opt.outputDir = args[++i];
            continue;
        }
        if (a == "--include-dir" || a == "-I") {
            if (i + 1 >= args.size()) {
                std::cerr << "error: -I/--include-dir requires a directory\n";
                return 2;
            }
            opt.includeDirs.push_back(args[++i]);
            continue;
        }
        if (a.size() > 2 && a.compare(0, 2, "-I") == 0) {
            opt.includeDirs.push_back(a.substr(2));
            continue;
        }
        if (a == "--max-md-lines" ||
            (a.size() >= 15 && a.compare(0, 15, "--max-md-lines=") == 0)) {
            std::string value;
            if (a == "--max-md-lines") {
                if (i + 1 >= args.size()) {
                    std::cerr << "error: --max-md-lines requires a number\n";
                    return 2;
                }
                value = args[++i];
            } else {
                value = a.substr(15);
            }
            errno = 0;
            char* end = NULL;
            unsigned long parsed = std::strtoul(value.c_str(), &end, 10);
            if (value.empty() || errno != 0 || end == NULL || *end != '\0' ||
                parsed < 100) {
                std::cerr
                    << "error: --max-md-lines must be a number >= 100\n";
                return 2;
            }
            opt.maxMdLines = static_cast<size_t>(parsed);
            continue;
        }
        if (!a.empty() && a[0] == '-') {
            std::cerr << "error: unknown option: " << a << "\n";
            return 2;
        }
        positional.push_back(a);
    }
    if (opt.inputDir.empty() && !positional.empty()) {
        opt.inputDir = positional[0];
        positional.erase(positional.begin());
    }
    if (opt.outputDir.empty() && !positional.empty()) {
        opt.outputDir = positional[0];
        positional.erase(positional.begin());
    }
    if (!positional.empty()) {
        std::cerr << "error: unexpected positional argument: "
                  << positional[0] << "\n";
        return 2;
    }
    if (opt.inputDir.empty()) {
        printUsage();
        return 2;
    }
    if (opt.entry.empty()) opt.entry = "main.f90";
    if (opt.outputDir.empty()) opt.outputDir = "forscan_output";
    Scanner scanner;
    scanner.opt = opt;
    if (!scanner.run()) return 1;
    return 0;
}












bool Scanner::isModuleDefinition(const Stmt& st) const {
    int i = coreStart(st);
    int n = static_cast<int>(st.toks.size());
    if (i >= n || !isKeyword(st, i, "module")) return false;
    if (i + 1 >= n) return false;
    const std::string& next = st.toks[i + 1].lower;
    if (next == "subroutine" || next == "function" || next == "procedure")
        return false;
    return st.toks[i + 1].kind == Token::Ident;
}

bool Scanner::isUnitStart(const Stmt& st, ProcKind& kind, int& keywordPos,
                          std::string& name, std::vector<std::string>& args,
                          std::string& resultName, std::string& signature,
                          std::string& returnType, bool& recursive, bool& pure,
                          bool& elemental) const {
    const std::vector<Token>& t = st.toks;
    int start = coreStart(st);
    int n = static_cast<int>(t.size());
    if (start >= n) return false;
    const std::string first = t[start].kind == Token::Ident ? t[start].lower
                                                            : std::string();
    if (first.empty()) return false;
    static const char* firstAllowed[] = {
        "subroutine", "function", "recursive", "pure", "elemental",
        "impure", "non_recursive", "module", "integer", "real", "double",
        "complex", "logical", "character", "type", "class", NULL};
    bool firstOk = false;
    for (int k = 0; firstAllowed[k]; ++k)
        if (first == firstAllowed[k]) firstOk = true;
    if (!firstOk) return false;

    int depth = 0;
    int kp = -1;
    for (int i = start; i < n; ++i) {
        if (t[i].text == "(") ++depth;
        else if (t[i].text == ")") {
            if (depth > 0) --depth;
        }
        if (depth == 0 && t[i].kind == Token::Ident &&
            (t[i].lower == "subroutine" || t[i].lower == "function")) {
            kp = i;
            break;
        }
        if (depth == 0 &&
            (t[i].text == "=" || t[i].text == "=>" || t[i].text == "::" ||
             t[i].text == "%"))
            return false;
    }
    if (kp < 0) return false;
    if (kp + 1 >= n || t[kp + 1].kind != Token::Ident) return false;
    name = t[kp + 1].text;
    kind = t[kp].lower == "function" ? ProcFunction : ProcSubroutine;

    recursive = pure = elemental = false;
    std::vector<Token> prefix;
    for (int i = start; i < kp; ++i) {
        const std::string& w = t[i].lower;
        if (t[i].kind == Token::Ident &&
            (w == "recursive" || w == "pure" || w == "elemental" ||
             w == "impure" || w == "non_recursive" || w == "module")) {
            if (w == "recursive") recursive = true;
            if (w == "pure") pure = true;
            if (w == "elemental") elemental = true;
            continue;
        }
        prefix.push_back(t[i]);
    }
    returnType = prefix.empty() ? std::string()
                                : tokensToSource(prefix, 0, prefix.size());

    int j = kp + 2;
    if (j < n && t[j].text == "(") {
        int close = findMatchingParen(t, j);
        if (close < 0) return false;
        std::vector<std::pair<int, int> > parts;
        splitTopLevel(t, j + 1, close, parts);
        for (size_t p = 0; p < parts.size(); ++p) {
            int a = parts[p].first;
            int b = parts[p].second;
            if (a < b && t[a].kind == Token::Ident) args.push_back(t[a].text);
            else if (a < b && t[a].text == "*") args.push_back("*");
        }
        j = close + 1;
    }
    for (int i = j; i + 1 < n; ++i) {
        if (t[i].kind == Token::Ident && t[i].lower == "result" &&
            t[i + 1].text == "(") {
            int close = findMatchingParen(t, i + 1);
            if (close > i + 2 && t[i + 2].kind == Token::Ident)
                resultName = t[i + 2].text;
            break;
        }
    }
    signature = tokensToSource(t, static_cast<size_t>(start), t.size());
    keywordPos = kp;
    return true;
}

bool Scanner::looksLikeProcedureStart(const Stmt& st) const {
    ProcKind k = ProcSubroutine;
    int kp = 0;
    std::string n, r, sig, rt;
    std::vector<std::string> a;
    bool rec = false, pure = false, elem = false;
    return isUnitStart(st, k, kp, n, a, r, sig, rt, rec, pure, elem);
}

bool Scanner::isInterfaceStart(const Stmt& st) const {
    int i = coreStart(st);
    if (i < static_cast<int>(st.toks.size()) && isKeyword(st, i, "abstract"))
        ++i;
    return i < static_cast<int>(st.toks.size()) &&
           isKeyword(st, i, "interface");
}

bool Scanner::isTypeDefinitionStart(const Stmt& st) const {
    int i = coreStart(st);
    if (i >= static_cast<int>(st.toks.size()) || !isKeyword(st, i, "type"))
        return false;
    ++i;
    if (i >= static_cast<int>(st.toks.size())) return false;
    if (st.toks[i].text == "(") return false;
    if (st.toks[i].kind == Token::Ident && st.toks[i].lower == "is")
        return false;
    return true;
}

bool Scanner::isEndOfUnit(const Stmt& st, const std::string& what,
                          std::string* found) const {
    int i = coreStart(st);
    int n = static_cast<int>(st.toks.size());
    if (i >= n || !isKeyword(st, i, "end")) return false;
    if (i + 1 >= n) {
        if (found) *found = "";
        return true;
    }
    if (st.toks[i + 1].kind != Token::Ident) return false;
    const std::string next = st.toks[i + 1].lower;
    static const char* blockEnders[] = {
        "if", "do", "select", "associate", "block", "where", "forall",
        "critical", "team", "type", "interface", "enum", "submodule", NULL};
    for (int k = 0; blockEnders[k]; ++k)
        if (next == blockEnders[k]) return false;
    if (next == what) {
        if (found) *found = next;
        return true;
    }
    if ((what == "subroutine" || what == "function") &&
        (next == "subroutine" || next == "function")) {
        if (found) *found = next;
        return true;
    }
    if (next == "program" || next == "module") {
        if (found) *found = next;
        return true;
    }
    return false;
}

bool Scanner::parseTypeSpec(const std::vector<Token>& t, int start,
                            int& after, std::string& typeSpec) const {
    int n = static_cast<int>(t.size());
    if (start >= n || t[start].kind != Token::Ident) return false;
    int i = start;
    std::string k = t[i].lower;
    if (k == "double") {
        if (i + 1 >= n || t[i + 1].lower != "precision") return false;
        i += 2;
        if (i < n && t[i].kind == Token::Ident && t[i].lower == "complex")
            ++i;
    } else if (k == "integer" || k == "real" || k == "complex" ||
               k == "logical" || k == "character") {
        ++i;
    } else if (k == "type" || k == "class" || k == "procedure") {
        ++i;
        if (i >= n || t[i].text != "(") return false;
        int close = findMatchingParen(t, i);
        if (close < 0) return false;
        i = close + 1;
        typeSpec = tokensToSource(t, static_cast<size_t>(start),
                                  static_cast<size_t>(i));
        after = i;
        return true;
    } else {
        return false;
    }
    if (i < n && t[i].text == "*") {
        ++i;
        if (i < n && t[i].text == "(") {
            int close = findMatchingParen(t, i);
            if (close < 0) return false;
            i = close + 1;
        } else if (i < n && t[i].kind == Token::Number) {
            ++i;
        }
    } else if (i < n && t[i].text == "(") {
        int close = findMatchingParen(t, i);
        if (close < 0) return false;
        i = close + 1;
    }
    typeSpec = tokensToSource(t, static_cast<size_t>(start),
                              static_cast<size_t>(i));
    after = i;
    return true;
}

void Scanner::parseAttributeList(const std::vector<Token>& t, int a, int b,
                                 std::string& attrs, std::string& intent,
                                 bool& isSave, bool& isPointer,
                                 bool& isAllocatable, bool& isParameter,
                                 int& explicitVisibility,
                                 std::string& baseDims) const {
    std::vector<std::pair<int, int> > parts;
    splitTopLevel(t, a, b, parts);
    for (size_t p = 0; p < parts.size(); ++p) {
        int x = parts[p].first;
        int y = parts[p].second;
        if (x >= y || t[x].kind != Token::Ident) continue;
        const std::string k = t[x].lower;
        if (!isAttrKeyword(k)) continue;
        std::string seg = tokensToSource(t, static_cast<size_t>(x),
                                         static_cast<size_t>(y));
        if (!attrs.empty()) attrs += ", ";
        attrs += seg;
        if (k == "save") isSave = true;
        else if (k == "pointer") isPointer = true;
        else if (k == "allocatable") isAllocatable = true;
        else if (k == "parameter") isParameter = true;
        else if (k == "public") explicitVisibility = 1;
        else if (k == "private") explicitVisibility = 0;
        else if (k == "intent" || k == "dimension") {
            int open = x + 1;
            if (open < y && t[open].text == "(") {
                int close = findMatchingParen(t, open);
                if (close > open && close < y) {
                    std::string inside = tokensToSource(
                        t, static_cast<size_t>(open + 1),
                        static_cast<size_t>(close));
                    if (k == "intent") intent = inside;
                    else baseDims = "(" + inside + ")";
                }
            }
        }
    }
}

int Scanner::findVarInScope(int ownerModule, int ownerProc,
                            const std::string& lower) const {
    const std::vector<int>* ids = NULL;
    if (ownerProc >= 0 && ownerProc < static_cast<int>(procs.size()))
        ids = &procs[ownerProc].varIds;
    else if (ownerModule >= 0 &&
             ownerModule < static_cast<int>(modules.size()))
        ids = &modules[ownerModule].varIds;
    if (!ids) return -1;
    for (size_t i = 0; i < ids->size(); ++i) {
        int vid = (*ids)[i];
        if (vid >= 0 && vid < static_cast<int>(vars.size()) &&
            vars[vid].lower == lower)
            return vid;
    }
    return -1;
}

int Scanner::createVariable(const Variable& v, int ownerModule,
                            int ownerProc) {
    int existing = findVarInScope(ownerModule, ownerProc, v.lower);
    if (existing >= 0) {
        Variable& e = vars[existing];
        if (!v.typeSpec.empty()) e.typeSpec = v.typeSpec;
        if (!v.dims.empty()) e.dims = v.dims;
        if (!v.attrs.empty()) {
            if (e.attrs.empty()) e.attrs = v.attrs;
            else if (e.attrs.find(v.attrs) == std::string::npos)
                e.attrs += ", " + v.attrs;
        }
        if (!v.intent.empty()) e.intent = v.intent;
        if (v.hasInit) {
            e.hasInit = true;
            e.initText = v.initText;
        }
        if (v.isSave) e.isSave = true;
        if (v.isPointer) e.isPointer = true;
        if (v.isAllocatable) e.isAllocatable = true;
        if (v.isParameter) e.isParameter = true;
        if (v.isCommon) {
            e.isCommon = true;
            e.commonBlock = v.commonBlock;
        }
        if (v.explicitVisibility >= 0)
            e.explicitVisibility = v.explicitVisibility;
        if (v.scopeKind != VarLocal || e.scopeKind == VarLocal) {
            // Do not let a later COMMON or declaration downgrade Arg/Result.
            if (e.scopeKind != VarArg && e.scopeKind != VarResult)
                e.scopeKind = v.scopeKind;
        }
        if (e.fileId < 0) {
            e.fileId = v.fileId;
            e.line = v.line;
        }
        if (v.fileId >= 0 && e.fileId < 0) e.fileId = v.fileId;
        return existing;
    }
    Variable nv = v;
    nv.lower = lowerAscii(nv.name);
    nv.ownerModule = ownerModule;
    nv.ownerProc = ownerProc;
    int id = static_cast<int>(vars.size());
    vars.push_back(nv);
    if (ownerProc >= 0 && ownerProc < static_cast<int>(procs.size()))
        procs[ownerProc].varIds.push_back(id);
    else if (ownerModule >= 0 &&
             ownerModule < static_cast<int>(modules.size()))
        modules[ownerModule].varIds.push_back(id);
    return id;
}

int Scanner::createPlaceholderVariable(const std::string& name,
                                       const std::string& typeSpec,
                                       int scopeKind, int ownerModule,
                                       int ownerProc, int fileId, int line) {
    Variable v;
    v.name = name;
    v.lower = lowerAscii(name);
    v.typeSpec = typeSpec;
    v.scopeKind = scopeKind;
    v.fileId = fileId;
    v.line = line;
    if (typeSpec.empty()) v.attrs = "implicitly typed; declaration not found";
    return createVariable(v, ownerModule, ownerProc);
}

void Scanner::parseEntityList(const std::vector<Token>& t, int a, int b,
                              const std::string& typeSpec,
                              const std::string& attrs, const std::string& intent,
                              const std::string& baseDims, bool isSave,
                              bool isPointer, bool isAllocatable,
                              bool isParameter, int explicitVisibility,
                              int ownerModule, int ownerProc, int fileId,
                              int line) {
    std::vector<std::pair<int, int> > parts;
    splitTopLevel(t, a, b, parts);
    for (size_t p = 0; p < parts.size(); ++p) {
        int x = parts[p].first;
        int y = parts[p].second;
        if (x >= y || t[x].kind != Token::Ident) continue;
        std::string name = t[x].text;
        int q = x + 1;
        std::string dims = baseDims;
        if (q < y && t[q].text == "(") {
            int close = findMatchingParen(t, q);
            if (close > q && close < y) {
                dims = "(" + tokensToSource(t, static_cast<size_t>(q + 1),
                                            static_cast<size_t>(close)) +
                       ")";
                q = close + 1;
            }
        }
        if (q < y && t[q].text == "*") {
            ++q;
            if (q < y) ++q;
        }
        bool hasInit = false;
        std::string initText;
        int depth = 0;
        for (int i = q; i < y; ++i) {
            if (t[i].text == "(" || t[i].text == "[") ++depth;
            else if (t[i].text == ")" || t[i].text == "]") {
                if (depth > 0) --depth;
            }
            if (depth == 0 && (t[i].text == "=" || t[i].text == "=>")) {
                hasInit = true;
                initText = joinTokens(t, static_cast<size_t>(i + 1),
                                      static_cast<size_t>(y));
                if (static_cast<int>(initText.size()) > kMaxInitText) {
                    initText = initText.substr(0, kMaxInitText) + " ...";
                }
                break;
            }
        }
        Variable v;
        v.name = name;
        v.lower = lowerAscii(name);
        v.typeSpec = typeSpec;
        v.dims = dims;
        v.attrs = attrs;
        v.intent = intent;
        v.hasInit = hasInit;
        v.initText = initText;
        v.isSave = isSave;
        v.isPointer = isPointer;
        v.isAllocatable = isAllocatable;
        v.isParameter = isParameter;
        v.explicitVisibility = explicitVisibility;
        v.scopeKind = (ownerProc >= 0) ? VarLocal : VarModule;
        v.fileId = fileId;
        v.line = line;
        createVariable(v, ownerModule, ownerProc);
    }
}

void Scanner::parseDeclaration(const Stmt& st, int ownerModule,
                               int ownerProc) {
    const std::vector<Token>& t = st.toks;
    int n = static_cast<int>(t.size());
    int start = coreStart(st);
    if (start >= n) return;
    if (t[start].kind != Token::Ident) return;
    if (t[start].lower == "type" && isTypeDefinitionStart(st)) return;
    if (!isTypeSpecKeyword(t[start].lower)) return;
    int after = start;
    std::string typeSpec;
    if (!parseTypeSpec(t, start, after, typeSpec)) return;

    std::string attrs, intent, baseDims;
    bool isSave = false, isPointer = false, isAllocatable = false,
         isParameter = false;
    int explicitVisibility = -1;
    int entityA = after;
    int dd = -1;
    int depth = 0;
    for (int i = after; i < n; ++i) {
        if (t[i].text == "(" || t[i].text == "[") ++depth;
        else if (t[i].text == ")" || t[i].text == "]") {
            if (depth > 0) --depth;
        } else if (depth == 0 && t[i].text == "::") {
            dd = i;
            break;
        }
    }
    if (dd >= 0) {
        parseAttributeList(t, after, dd, attrs, intent, isSave, isPointer,
                           isAllocatable, isParameter, explicitVisibility,
                           baseDims);
        entityA = dd + 1;
    } else if (after < n && t[after].text == ",") {
        // Attributes without "::" are uncommon and ambiguous.  Parse the
        // leading known attributes; the rest is treated as the entity list.
        int p = after;
        int lastAttrEnd = after;
        while (p < n && t[p].text == ",") {
            int q = p + 1;
            if (q >= n || t[q].kind != Token::Ident ||
                !isAttrKeyword(t[q].lower))
                break;
            int e = q + 1;
            if (e < n && t[e].text == "(") {
                int close = findMatchingParen(t, e);
                if (close < 0) break;
                e = close + 1;
            }
            // If an identifier follows without a comma, this segment also
            // contains entities (non-standard form); leave it to the parser
            // below and report no attributes for that declaration.
            lastAttrEnd = e;
            p = e;
            if (p < n && t[p].text != ",") break;
        }
        if (lastAttrEnd > after) {
            parseAttributeList(t, after, lastAttrEnd, attrs, intent, isSave,
                               isPointer, isAllocatable, isParameter,
                               explicitVisibility, baseDims);
            entityA = lastAttrEnd;
            if (entityA < n && t[entityA].text == ",") ++entityA;
        }
    }
    parseEntityList(t, entityA, n, typeSpec, attrs, intent, baseDims, isSave,
                    isPointer, isAllocatable, isParameter, explicitVisibility,
                    ownerModule, ownerProc, st.fileId, st.line);
}

void Scanner::parseSaveStatement(const Stmt& st, int ownerModule,
                                 int ownerProc) {
    int i = coreStart(st) + 1;
    int n = static_cast<int>(st.toks.size());
    if (i < n && st.toks[i].text == "::") ++i;
    if (i >= n) {
        std::vector<int>* ids = NULL;
        if (ownerProc >= 0) ids = &procs[ownerProc].varIds;
        else if (ownerModule >= 0) ids = &modules[ownerModule].varIds;
        if (ids) {
            for (size_t k = 0; k < ids->size(); ++k)
                vars[(*ids)[k]].isSave = true;
        }
        return;
    }
    std::vector<std::pair<int, int> > parts;
    splitTopLevel(st.toks, i, n, parts);
    for (size_t p = 0; p < parts.size(); ++p) {
        int a = parts[p].first;
        if (a < parts[p].second && st.toks[a].kind == Token::Ident) {
            int vid = findVarInScope(ownerModule, ownerProc,
                                     st.toks[a].lower);
            if (vid >= 0) vars[vid].isSave = true;
        }
    }
}

void Scanner::parseAttrOnlyStatement(const Stmt& st, int ownerModule,
                                     int ownerProc) {
    int i = coreStart(st);
    int n = static_cast<int>(st.toks.size());
    if (i >= n) return;
    std::string k = st.toks[i].lower;
    if (k == "save") {
        parseSaveStatement(st, ownerModule, ownerProc);
        return;
    }
    if (k == "external" || k == "intrinsic" || k == "import" ||
        k == "format" || k == "data" || k == "namelist" ||
        k == "equivalence")
        return;
    if (!isAttrKeyword(k)) return;
    int p = i + 1;
    std::string dims;
    std::string attrArg;
    if (k == "dimension" && p < n && st.toks[p].text == "(") {
        int close = findMatchingParen(st.toks, p);
        if (close > p) {
            dims = "(" + tokensToSource(st.toks, static_cast<size_t>(p + 1),
                                        static_cast<size_t>(close)) +
                   ")";
            p = close + 1;
        }
    } else if (p < n && st.toks[p].text == "(") {
        int close = findMatchingParen(st.toks, p);
        if (close > p) {
            if (k == "intent")
                attrArg = tokensToSource(st.toks,
                                         static_cast<size_t>(p + 1),
                                         static_cast<size_t>(close));
            p = close + 1;
        }
    }
    if (p < n && st.toks[p].text == "::") ++p;
    std::vector<std::pair<int, int> > parts;
    splitTopLevel(st.toks, p, n, parts);
    for (size_t q = 0; q < parts.size(); ++q) {
        int a = parts[q].first;
        int b = parts[q].second;
        if (a >= b || st.toks[a].kind != Token::Ident) continue;
        int vid = findVarInScope(ownerModule, ownerProc,
                                 st.toks[a].lower);
        if (vid < 0) {
            vid = createPlaceholderVariable(st.toks[a].text,
                                            "unknown (declared by " + k + ")",
                                            VarLocal, ownerModule, ownerProc,
                                            st.fileId, st.line);
        }
        Variable& v = vars[vid];
        if (k == "save") v.isSave = true;
        else if (k == "pointer") v.isPointer = true;
        else if (k == "allocatable") v.isAllocatable = true;
        else if (k == "parameter") v.isParameter = true;
        else if (k == "dimension") {
            if (!dims.empty()) v.dims = dims;
            if (a + 1 < b && st.toks[a + 1].text == "(") {
                int close = findMatchingParen(st.toks, a + 1);
                if (close > a + 1 && close < b) {
                    v.dims = "(" +
                             tokensToSource(st.toks,
                                            static_cast<size_t>(a + 2),
                                            static_cast<size_t>(close)) +
                             ")";
                }
            }
        } else if (k == "intent") {
            if (!attrArg.empty()) v.intent = attrArg;
        } else if (k == "public") {
            v.explicitVisibility = 1;
        } else if (k == "private") {
            v.explicitVisibility = 0;
        }
    }
}

void Scanner::parseCommonStatement(const Stmt& st, int ownerModule,
                                   int ownerProc, int fileId, int line) {
    int i = coreStart(st) + 1;
    int n = static_cast<int>(st.toks.size());
    if (i < n && st.toks[i].text == "::") ++i;
    std::string block;
    while (i < n) {
        if (st.toks[i].text == "/") {
            if (i + 1 < n && st.toks[i + 1].kind == Token::Ident) {
                block = st.toks[i + 1].text;
                i += 1;
                if (i < n && st.toks[i].text == "/") ++i;
            } else {
                ++i;
            }
            continue;
        }
        int start = i;
        while (i < n && st.toks[i].text != "/") ++i;
        int end = i;
        if (start >= end) continue;
        std::vector<std::pair<int, int> > parts;
        splitTopLevel(st.toks, start, end, parts);
        for (size_t p = 0; p < parts.size(); ++p) {
            int a = parts[p].first;
            int b = parts[p].second;
            if (a >= b || st.toks[a].kind != Token::Ident) continue;
            std::string dims;
            if (a + 1 < b && st.toks[a + 1].text == "(") {
                int close = findMatchingParen(st.toks, a + 1);
                if (close > a + 1 && close < b) {
                    dims = "(" +
                           tokensToSource(st.toks,
                                          static_cast<size_t>(a + 2),
                                          static_cast<size_t>(close)) +
                           ")";
                }
            }
            int vid = findVarInScope(ownerModule, ownerProc,
                                     st.toks[a].lower);
            if (vid < 0) {
                vid = createPlaceholderVariable(
                    st.toks[a].text, "unknown (COMMON member)", VarCommon,
                    ownerModule, ownerProc, fileId, line);
            }
            Variable& v = vars[vid];
            v.isCommon = true;
            v.isSave = true;
            v.commonBlock = block;
            if (!dims.empty()) v.dims = dims;
            if (v.scopeKind != VarArg && v.scopeKind != VarResult)
                v.scopeKind = VarCommon;
        }
    }
}

void Scanner::parseVisibility(const Stmt& st, ModuleUnit& mod) {
    int i = coreStart(st);
    int n = static_cast<int>(st.toks.size());
    if (i >= n || st.toks[i].kind != Token::Ident) return;
    std::string k = st.toks[i].lower;
    if (k != "public" && k != "private") return;
    ++i;
    if (i < n && st.toks[i].text == "::") ++i;
    if (i >= n) {
        mod.defaultPrivate = (k == "private");
        return;
    }
    std::vector<std::pair<int, int> > parts;
    splitTopLevel(st.toks, i, n, parts);
    for (size_t p = 0; p < parts.size(); ++p) {
        int a = parts[p].first;
        int b = parts[p].second;
        if (a >= b || st.toks[a].kind != Token::Ident) continue;
        std::string name = lowerAscii(st.toks[a].text);
        if (k == "public") {
            mod.publicNames.insert(name);
            mod.privateNames.erase(name);
        } else {
            mod.privateNames.insert(name);
            mod.publicNames.erase(name);
        }
    }
}

void Scanner::parseUse(const Stmt& st, std::vector<UseStmt>& out,
                       int fileId) {
    (void)fileId;
    const std::vector<Token>& t = st.toks;
    int i = coreStart(st) + 1;
    int n = static_cast<int>(t.size());
    UseStmt u;
    u.line = st.line;
    bool sawDoubleColon = false;
    int dc = -1;
    for (int k = i; k < n; ++k) {
        if (t[k].text == "::") {
            dc = k;
            sawDoubleColon = true;
            break;
        }
    }
    if (sawDoubleColon) {
        for (int k = i; k < dc; ++k)
            if (t[k].kind == Token::Ident && t[k].lower == "intrinsic")
                u.intrinsicModule = true;
        i = dc + 1;
    } else {
        if (i < n && t[i].text == ",") ++i;
        if (i < n && t[i].kind == Token::Ident && t[i].lower == "intrinsic") {
            u.intrinsicModule = true;
            ++i;
            if (i < n && t[i].text == "::") ++i;
        }
    }
    if (i >= n || t[i].kind != Token::Ident) {
        diag("Malformed USE statement", st.fileId, st.line);
        return;
    }
    u.moduleName = t[i].text;
    ++i;
    if (i < n && t[i].text == ",") ++i;
    if (i < n && t[i].kind == Token::Ident && t[i].lower == "only") {
        u.only = true;
        ++i;
        if (i < n && t[i].text == ":") ++i;
    }
    std::vector<std::pair<int, int> > parts;
    splitTopLevel(t, i, n, parts);
    for (size_t p = 0; p < parts.size(); ++p) {
        int a = parts[p].first;
        int b = parts[p].second;
        if (a >= b) continue;
        int arrow = -1;
        for (int k = a; k < b; ++k) {
            if (t[k].text == "=>") {
                arrow = k;
                break;
            }
        }
        if (arrow >= 0) {
            if (arrow > a && arrow + 1 < b &&
                t[a].kind == Token::Ident &&
                t[arrow + 1].kind == Token::Ident) {
                u.items.push_back(std::make_pair(
                    lowerAscii(t[a].text), lowerAscii(t[arrow + 1].text)));
            }
        } else if (t[a].kind == Token::Ident) {
            u.items.push_back(
                std::make_pair(lowerAscii(t[a].text), lowerAscii(t[a].text)));
        }
    }
    out.push_back(u);
}

void Scanner::parseComponentStatement(const Stmt& st, TypeDef& td,
                                      int fileId) {
    (void)fileId;
    const std::vector<Token>& t = st.toks;
    int n = static_cast<int>(t.size());
    int start = coreStart(st);
    if (start >= n || !isTypeSpecKeyword(t[start].lower)) return;
    int after = start;
    std::string typeSpec;
    if (!parseTypeSpec(t, start, after, typeSpec)) return;
    std::string attrs, intent;
    int explicitVisibility = -1;
    bool isSave = false, isPointer = false, isAllocatable = false,
         isParameter = false;
    std::string baseDims;
    int dd = -1;
    int depth = 0;
    for (int i = after; i < n; ++i) {
        if (t[i].text == "(" || t[i].text == "[") ++depth;
        else if (t[i].text == ")" || t[i].text == "]") {
            if (depth > 0) --depth;
        } else if (depth == 0 && t[i].text == "::") {
            dd = i;
            break;
        }
    }
    int entityA = after;
    if (dd >= 0) {
        parseAttributeList(t, after, dd, attrs, intent, isSave, isPointer,
                           isAllocatable, isParameter, explicitVisibility,
                           baseDims);
        entityA = dd + 1;
    }
    std::vector<std::pair<int, int> > parts;
    splitTopLevel(t, entityA, n, parts);
    for (size_t p = 0; p < parts.size(); ++p) {
        int a = parts[p].first;
        int b = parts[p].second;
        if (a >= b || t[a].kind != Token::Ident) continue;
        Component c;
        c.name = t[a].text;
        c.typeSpec = typeSpec;
        c.attrs = attrs;
        c.intent = intent;
        c.line = st.line;
        c.dims = baseDims;
        int q = a + 1;
        if (q < b && t[q].text == "(") {
            int close = findMatchingParen(t, q);
            if (close > q && close < b) {
                c.dims = "(" +
                         tokensToSource(t, static_cast<size_t>(q + 1),
                                        static_cast<size_t>(close)) +
                         ")";
                q = close + 1;
            }
        }
        int d2 = 0;
        for (int i = q; i < b; ++i) {
            if (t[i].text == "(" || t[i].text == "[") ++d2;
            else if (t[i].text == ")" || t[i].text == "]") {
                if (d2 > 0) --d2;
            }
            if (d2 == 0 && (t[i].text == "=" || t[i].text == "=>")) {
                c.hasInit = true;
                c.initText = joinTokens(t, static_cast<size_t>(i + 1),
                                        static_cast<size_t>(b));
                if (static_cast<int>(c.initText.size()) > kMaxInitText)
                    c.initText = c.initText.substr(0, kMaxInitText) + " ...";
                break;
            }
        }
        td.components.push_back(c);
    }
}

void Scanner::parseDerivedType(std::vector<Stmt>& stmts, size_t& i,
                               int ownerModule, int ownerProc) {
    Stmt& header = stmts[i];
    const std::vector<Token>& ht = header.toks;
    int n = static_cast<int>(ht.size());
    int start = coreStart(header);
    int namePos = -1;
    int dc = -1;
    int depth = 0;
    for (int k = start + 1; k < n; ++k) {
        if (ht[k].text == "(" || ht[k].text == "[") ++depth;
        else if (ht[k].text == ")" || ht[k].text == "]") {
            if (depth > 0) --depth;
        }
        if (depth == 0 && ht[k].text == "::") {
            dc = k;
            break;
        }
    }
    if (dc >= 0) {
        if (dc + 1 < n && ht[dc + 1].kind == Token::Ident) namePos = dc + 1;
    } else {
        for (int k = start + 1; k < n; ++k) {
            if (ht[k].kind == Token::Ident && ht[k].lower != "is" &&
                ht[k].lower != "extends" && ht[k].lower != "bind" &&
                ht[k].lower != "public" && ht[k].lower != "private" &&
                ht[k].lower != "abstract") {
                namePos = k;
                break;
            }
        }
    }
    if (namePos < 0) {
        diag("Cannot determine derived type name", header.fileId, header.line);
        ++i;
        return;
    }
    TypeDef td;
    td.name = ht[namePos].text;
    td.lower = lowerAscii(td.name);
    td.ownerModule = ownerModule;
    td.ownerProc = ownerProc;
    td.fileId = header.fileId;
    td.line = header.line;
    td.isPublic = true;
    // Attribute-driven visibility on the header.
    for (int k = start; k < namePos; ++k) {
        if (ht[k].kind == Token::Ident) {
            if (ht[k].lower == "public") td.isPublic = true;
            if (ht[k].lower == "private") td.isPublic = false;
        }
    }
    int tid = static_cast<int>(types.size());
    types.push_back(td);
    if (ownerModule >= 0 &&
        ownerModule < static_cast<int>(modules.size()))
        modules[ownerModule].typeIds.push_back(tid);
    ++i;
    bool skippingBindings = false;
    while (i < stmts.size()) {
        Stmt& st = stmts[i];
        int cs = coreStart(st);
        if (st.toks.empty()) {
            ++i;
            continue;
        }
        if (cs < static_cast<int>(st.toks.size()) &&
            isKeyword(st, cs, "end")) {
            if (cs + 1 < static_cast<int>(st.toks.size())) {
                std::string next = st.toks[cs + 1].lower;
                if (next == "type") {
                    ++i;
                    break;
                }
            } else {
                ++i;
                break;
            }
        }
        if (cs < static_cast<int>(st.toks.size()) &&
            isKeyword(st, cs, "contains")) {
            skippingBindings = true;
            ++i;
            continue;
        }
        if (skippingBindings) {
            ++i;
            continue;
        }
        if (cs < static_cast<int>(st.toks.size()) &&
            (isKeyword(st, cs, "private") || isKeyword(st, cs, "public") ||
             isKeyword(st, cs, "sequence"))) {
            ++i;
            continue;
        }
        if (isTypeSpecKeyword(st.toks[cs].lower)) {
            parseComponentStatement(st, types[tid], st.fileId);
            ++i;
            continue;
        }
        diag("Unhandled statement in derived type " + td.name,
             st.fileId, st.line);
        ++i;
    }
    if (i >= stmts.size()) {
        diag("Missing END TYPE for " + td.name, header.fileId, header.line);
    }
}

void Scanner::skipInterfaceBlock(std::vector<Stmt>& stmts, size_t& i,
                                 int fileId, int line) {
    int depth = 0;
    while (i < stmts.size()) {
        Stmt& st = stmts[i];
        if (isInterfaceStart(st)) {
            ++depth;
        } else {
            int cs = coreStart(st);
            if (cs < static_cast<int>(st.toks.size()) &&
                isKeyword(st, cs, "end") && cs + 1 <
                    static_cast<int>(st.toks.size()) &&
                isKeyword(st, cs + 1, "interface")) {
                if (depth > 0) --depth;
                if (depth == 0) {
                    ++i;
                    ++countInterfacesSkipped;
                    return;
                }
            }
        }
        ++i;
    }
    diag("Unterminated INTERFACE block", fileId, line);
    ++countInterfacesSkipped;
}

bool Scanner::moduleHasPublicType(int moduleId,
                                  const std::string& lower) const {
    if (moduleId < 0 || moduleId >= static_cast<int>(modules.size()))
        return false;
    const ModuleUnit& mod = modules[moduleId];
    for (size_t k = 0; k < mod.typeIds.size(); ++k) {
        const TypeDef& td = types[mod.typeIds[k]];
        if (td.lower == lower && td.isPublic) return true;
    }
    return false;
}

void Scanner::parseInterfaceBlock(std::vector<Stmt>& stmts, size_t& i,
                                  int ownerModule, int ownerProc) {
    if (i >= stmts.size()) return;
    Stmt& header = stmts[i];
    int cs = coreStart(header);
    int n = static_cast<int>(header.toks.size());
    bool abstract = false;
    if (cs < n && isKeyword(header, cs, "abstract")) {
        abstract = true;
        ++cs;
    }
    if (abstract) {
        skipInterfaceBlock(stmts, i, header.fileId, header.line);
        return;
    }
    std::string genericName;
    if (cs + 1 < n && header.toks[cs + 1].kind == Token::Ident) {
        const std::string& w = header.toks[cs + 1].lower;
        if (w != "operator" && w != "assignment" && w != "module" &&
            w != "subroutine" && w != "function" && w != "procedure" &&
            w != "end")
            genericName = header.toks[cs + 1].text;
    }
    ++i;
    std::vector<std::string> targetNames;
    bool closed = false;
    while (i < stmts.size()) {
        Stmt& st = stmts[i];
        if (st.toks.empty()) {
            ++i;
            continue;
        }
        int c = coreStart(st);
        int sn = static_cast<int>(st.toks.size());
        if (c >= sn) {
            ++i;
            continue;
        }
        if (isKeyword(st, c, "end") && c + 1 < sn &&
            isKeyword(st, c + 1, "interface")) {
            ++i;
            closed = true;
            break;
        }
        if (isKeyword(st, c, "module") && c + 1 < sn &&
            isKeyword(st, c + 1, "procedure")) {
            int p = c + 2;
            if (p < sn && st.toks[p].text == "::") ++p;
            std::vector<std::pair<int, int> > parts;
            splitTopLevel(st.toks, p, sn, parts);
            for (size_t k = 0; k < parts.size(); ++k) {
                int a = parts[k].first;
                if (a < parts[k].second &&
                    st.toks[a].kind == Token::Ident)
                    targetNames.push_back(st.toks[a].text);
            }
            ++i;
            continue;
        }
        if (looksLikeProcedureStart(st)) {
            size_t before = procs.size();
            parseProcedure(stmts, i, ownerModule, ownerProc, true);
            if (procs.size() > before)
                targetNames.push_back(procs[before].name);
            continue;
        }
        if (isInterfaceStart(st)) {
            // A nested interface is unusual; skip it without making it a
            // top-level generic.
            skipInterfaceBlock(stmts, i, st.fileId, st.line);
            continue;
        }
        ++i;
    }
    if (!closed)
        diag("Missing END INTERFACE", header.fileId, header.line);
    if (genericName.empty()) return;
    Procedure p;
    p.id = static_cast<int>(procs.size());
    p.kind = ProcSubroutine;
    p.name = genericName;
    p.lower = lowerAscii(genericName);
    p.signature = "interface " + genericName;
    p.fileId = header.fileId;
    p.line = header.line;
    p.endLine = header.line;
    p.hostModule = ownerModule;
    p.parentProc = ownerProc;
    p.isPublic = true;
    p.isInterface = true;
    p.isGeneric = true;
    p.genericTargetNames = targetNames;
    int pid = p.id;
    procs.push_back(p);
    if (ownerModule >= 0 && ownerModule < static_cast<int>(modules.size()))
        modules[ownerModule].procIds.push_back(pid);
    if (ownerProc >= 0 && ownerProc < static_cast<int>(procs.size()))
        procs[ownerProc].childProcIds.push_back(pid);
    finalizeProcedureData(pid);
}

void Scanner::resolveGenericInterfaces() {
    for (size_t pi = 0; pi < procs.size(); ++pi) {
        if (!procs[pi].isGeneric) continue;
        std::set<int> ids;
        for (size_t ti = 0; ti < procs[pi].genericTargetNames.size(); ++ti) {
            std::string want = lowerAscii(
                procs[pi].genericTargetNames[ti]);
            bool found = false;
            if (procs[pi].hostModule >= 0 &&
                procs[pi].hostModule < static_cast<int>(modules.size())) {
                const std::vector<int>& list =
                    modules[procs[pi].hostModule].procIds;
                for (size_t k = 0; k < list.size(); ++k) {
                    if (list[k] == procs[pi].id) continue;
                    if (procs[list[k]].lower == want) {
                        ids.insert(list[k]);
                        found = true;
                    }
                }
            }
            if (!found && procs[pi].parentProc >= 0 &&
                procs[pi].parentProc < static_cast<int>(procs.size())) {
                const std::vector<int>& list =
                    procs[procs[pi].parentProc].childProcIds;
                for (size_t k = 0; k < list.size(); ++k) {
                    if (list[k] == procs[pi].id) continue;
                    if (procs[list[k]].lower == want) {
                        ids.insert(list[k]);
                        found = true;
                    }
                }
            }
            if (!found)
                diag("Generic interface target not found: " + want,
                     procs[pi].fileId, procs[pi].line);
        }
        procs[pi].genericTargetIds.assign(ids.begin(), ids.end());
        for (size_t k = 0; k < procs[pi].genericTargetIds.size(); ++k) {
            if (procs[procs[pi].genericTargetIds[k]].kind == ProcFunction) {
                procs[pi].kind = ProcFunction;
                break;
            }
        }
    }
}


void Scanner::parseModule(std::vector<Stmt>& stmts, size_t& i) {
    if (i >= stmts.size()) return;
    Stmt& header = stmts[i];
    int start = coreStart(header);
    int n = static_cast<int>(header.toks.size());
    if (start + 1 >= n || header.toks[start + 1].kind != Token::Ident) {
        diag("Malformed MODULE statement", header.fileId, header.line);
        ++i;
        return;
    }
    ModuleUnit mod;
    mod.name = header.toks[start + 1].text;
    mod.lower = lowerAscii(mod.name);
    mod.fileId = header.fileId;
    mod.line = header.line;
    int mi = static_cast<int>(modules.size());
    modules.push_back(mod);
    ++i;
    bool inContains = false;
    bool ended = false;
    while (i < stmts.size()) {
        Stmt& st = stmts[i];
        if (st.toks.empty()) {
            ++i;
            continue;
        }
        if (isEndOfUnit(st, "module", NULL)) {
            ++i;
            ended = true;
            break;
        }
        int cs = coreStart(st);
        if (cs >= static_cast<int>(st.toks.size())) {
            ++i;
            continue;
        }
        if (isKeyword(st, cs, "contains")) {
            inContains = true;
            ++i;
            continue;
        }
        if (isInterfaceStart(st)) {
            parseInterfaceBlock(stmts, i, mi, -1);
            continue;
        }
        if (!inContains) {
            if (isTypeDefinitionStart(st)) {
                parseDerivedType(stmts, i, mi, -1);
                continue;
            }
            if (isKeyword(st, cs, "use")) {
                parseUse(st, modules[mi].uses, st.fileId);
                ++i;
                continue;
            }
            if (isKeyword(st, cs, "public") || isKeyword(st, cs, "private")) {
                parseVisibility(st, modules[mi]);
                ++i;
                continue;
            }
            if (isKeyword(st, cs, "implicit") ||
                isKeyword(st, cs, "import")) {
                ++i;
                continue;
            }
            if (isKeyword(st, cs, "common")) {
                parseCommonStatement(st, mi, -1, st.fileId, st.line);
                ++i;
                continue;
            }
            if (isTypeSpecKeyword(st.toks[cs].lower) ||
                isKeyword(st, cs, "dimension") ||
                isKeyword(st, cs, "parameter") ||
                isKeyword(st, cs, "save") ||
                isKeyword(st, cs, "allocatable") ||
                isKeyword(st, cs, "pointer") ||
                isKeyword(st, cs, "target") ||
                isKeyword(st, cs, "external") ||
                isKeyword(st, cs, "intrinsic")) {
                if (isTypeSpecKeyword(st.toks[cs].lower))
                    parseDeclaration(st, mi, -1);
                else
                    parseAttrOnlyStatement(st, mi, -1);
                ++i;
                continue;
            }
            if (isDeclarationKeyword(st.toks[cs].lower)) {
                parseAttrOnlyStatement(st, mi, -1);
                ++i;
                continue;
            }
            // Some module specification statements (equivalence, data,
            // namelist, format) carry no interface information we can use.
            ++i;
            continue;
        } else {
            if (looksLikeProcedureStart(st)) {
                parseProcedure(stmts, i, mi, -1, false);
                continue;
            }
            if (isTypeDefinitionStart(st)) {
                parseDerivedType(stmts, i, mi, -1);
                continue;
            }
            diag("Unexpected statement after CONTAINS in module " +
                     modules[mi].name,
                 st.fileId, st.line);
            ++i;
        }
    }
    if (!ended)
        diag("Missing END MODULE for " + modules[mi].name,
             modules[mi].fileId, modules[mi].line);
}

void Scanner::parseProgram(std::vector<Stmt>& stmts, size_t& i) {
    if (i >= stmts.size()) return;
    Stmt& header = stmts[i];
    int start = coreStart(header);
    int n = static_cast<int>(header.toks.size());
    std::string name = "main";
    if (start + 1 < n && header.toks[start + 1].kind == Token::Ident)
        name = header.toks[start + 1].text;
    Procedure p;
    p.id = static_cast<int>(procs.size());
    p.kind = ProcProgram;
    p.name = name;
    p.lower = lowerAscii(name);
    p.signature = "program " + name;
    p.fileId = header.fileId;
    p.line = header.line;
    p.isPublic = true;
    int pid = p.id;
    procs.push_back(p);
    ++i;
    parseProcedureBody(stmts, i, pid, "program", false);
}

void Scanner::parseProcedure(std::vector<Stmt>& stmts, size_t& i,
                             int hostModule, int parentProc,
                             bool isInterface) {
    if (i >= stmts.size()) return;
    Stmt& header = stmts[i];
    ProcKind kind = ProcSubroutine;
    int kp = -1;
    std::string name, resultName, signature, returnType;
    std::vector<std::string> args;
    bool rec = false, pure = false, elem = false;
    if (!isUnitStart(header, kind, kp, name, args, resultName, signature,
                     returnType, rec, pure, elem)) {
        diag("Malformed procedure header", header.fileId, header.line);
        ++i;
        return;
    }
    Procedure p;
    p.id = static_cast<int>(procs.size());
    p.kind = kind;
    p.name = name;
    p.lower = lowerAscii(name);
    p.signature = signature;
    p.returnType = returnType;
    p.resultName = resultName;
    p.fileId = header.fileId;
    p.line = header.line;
    p.hostModule = hostModule;
    p.parentProc = parentProc;
    p.isInterface = isInterface;
    p.recursive = rec;
    p.pure = pure;
    p.elemental = elem;
    p.argNames = args;
    p.isPublic = true;
    int pid = p.id;
    procs.push_back(p);
    if (hostModule >= 0 && hostModule < static_cast<int>(modules.size()))
        modules[hostModule].procIds.push_back(pid);
    if (parentProc >= 0 && parentProc < static_cast<int>(procs.size()))
        procs[parentProc].childProcIds.push_back(pid);
    ++i;
    parseProcedureBody(stmts, i, pid,
                       kind == ProcFunction ? "function" : "subroutine",
                       isInterface);
}

void Scanner::parseProcedureBody(std::vector<Stmt>& stmts, size_t& i,
                                  int procId, const std::string& endKind,
                                  bool isInterface) {
    bool inContains = false;
    bool ended = false;
    while (i < stmts.size()) {
        Stmt& st = stmts[i];
        if (st.toks.empty()) {
            ++i;
            continue;
        }
        if (isEndOfUnit(st, endKind, NULL)) {
            procs[procId].endLine = st.line;
            ++i;
            ended = true;
            break;
        }
        int cs = coreStart(st);
        if (cs >= static_cast<int>(st.toks.size())) {
            ++i;
            continue;
        }
        if (isInterfaceStart(st)) {
            parseInterfaceBlock(stmts, i, procs[procId].hostModule, procId);
            continue;
        }
        if (isKeyword(st, cs, "contains")) {
            inContains = true;
            ++i;
            continue;
        }
        if (isKeyword(st, cs, "use")) {
            parseUse(st, procs[procId].uses, st.fileId);
            ++i;
            continue;
        }
        if (isKeyword(st, cs, "implicit")) {
            ++i;
            continue;
        }
        if (!inContains && isTypeDefinitionStart(st)) {
            parseDerivedType(stmts, i, -1, procId);
            continue;
        }
        if (!inContains &&
            (isKeyword(st, cs, "public") || isKeyword(st, cs, "private"))) {
            // Applies to internal procedures; visibility of internal
            // procedures is not needed for the project report.
            ++i;
            continue;
        }
        if (isKeyword(st, cs, "common")) {
            parseCommonStatement(st, -1, procId, st.fileId, st.line);
            ++i;
            continue;
        }
        if (isTypeSpecKeyword(st.toks[cs].lower)) {
            parseDeclaration(st, -1, procId);
            ++i;
            continue;
        }
        if (isDeclarationKeyword(st.toks[cs].lower)) {
            parseAttrOnlyStatement(st, -1, procId);
            ++i;
            continue;
        }
        if (inContains) {
            if (looksLikeProcedureStart(st)) {
                int hostModule = procs[procId].hostModule;
                parseProcedure(stmts, i, hostModule, procId, false);
                continue;
            }
            diag("Unexpected statement after CONTAINS in " +
                     procs[procId].name,
                 st.fileId, st.line);
            ++i;
            continue;
        }
        if (isInterface) {
            // Interface bodies have no executable statements.
            ++i;
            continue;
        }
        if (isKeyword(st, cs, "entry")) {
            diag("ENTRY statement is not represented in the call graph",
                 st.fileId, st.line);
            ++i;
            continue;
        }
        procs[procId].stmts.push_back(st);
        ++i;
    }
    if (!ended) {
        diag("Missing END " + endKind + " for " + procs[procId].name,
             procs[procId].fileId, procs[procId].line);
    }
    finalizeProcedureData(procId);
}

void Scanner::finalizeProcedureData(int procId) {
    if (procId < 0 || procId >= static_cast<int>(procs.size())) return;
    {
        Procedure& p = procs[procId];
        for (size_t k = 0; k < p.argNames.size(); ++k) {
            if (p.argNames[k] == "*") continue;
            std::string ln = lowerAscii(p.argNames[k]);
            int vid = findVarInScope(-1, procId, ln);
            if (vid < 0) {
                vid = createPlaceholderVariable(
                    p.argNames[k],
                    "implicitly typed (no explicit declaration found)",
                    VarArg, -1, procId, p.fileId, p.line);
            }
            vars[vid].scopeKind = VarArg;
            bool seen = false;
            for (size_t z = 0; z < p.argIds.size(); ++z)
                if (p.argIds[z] == vid) seen = true;
            if (!seen) p.argIds.push_back(vid);
        }
        if (p.kind == ProcFunction) {
            std::string rn = p.resultName.empty() ? p.name : p.resultName;
            std::string ln = lowerAscii(rn);
            int vid = findVarInScope(-1, procId, ln);
            if (vid < 0) {
                vid = createPlaceholderVariable(
                    rn, p.returnType.empty()
                            ? std::string("implicitly typed function result")
                            : p.returnType,
                    VarResult, -1, procId, p.fileId, p.line);
            }
            vars[vid].scopeKind = VarResult;
            if (vars[vid].typeSpec.empty() && !p.returnType.empty())
                vars[vid].typeSpec = p.returnType;
            p.resultVarId = vid;
            if (p.returnType.empty() && !vars[vid].typeSpec.empty())
                p.returnType = vars[vid].typeSpec;
        }
        for (size_t k = 0; k < p.varIds.size(); ++k) {
            Variable& v = vars[p.varIds[k]];
            if (v.scopeKind != VarArg && v.scopeKind != VarResult) {
                if (v.isCommon) v.scopeKind = VarCommon;
                else v.scopeKind = VarLocal;
            }
            // A local variable with an initializer is implicitly SAVE.
            if (v.scopeKind == VarLocal && v.hasInit && !v.isParameter)
                v.isSave = true;
        }
    }
}

bool Scanner::moduleEntityVisible(const ModuleUnit& mod,
                                  const std::string& name) const {
    std::string ln = lowerAscii(name);
    if (mod.publicNames.find(ln) != mod.publicNames.end()) return true;
    if (mod.privateNames.find(ln) != mod.privateNames.end()) return false;
    // Own declarations may carry an explicit PUBLIC/PRIVATE attribute.
    for (size_t k = 0; k < mod.varIds.size(); ++k) {
        const Variable& v = vars[mod.varIds[k]];
        if (v.lower == ln && v.explicitVisibility >= 0)
            return v.explicitVisibility != 0;
    }
    return !mod.defaultPrivate;
}

void Scanner::finalizeModuleVisibility() {
    for (size_t m = 0; m < modules.size(); ++m) {
        ModuleUnit& mod = modules[m];
        for (size_t k = 0; k < mod.varIds.size(); ++k) {
            Variable& v = vars[mod.varIds[k]];
            v.isPublic = moduleEntityVisible(mod, v.lower);
            // Module variables have the lifetime of the program (implicit
            // SAVE), even if the SAVE attribute is not written.
            v.isSave = true;
        }
        for (size_t k = 0; k < mod.procIds.size(); ++k) {
            Procedure& p = procs[mod.procIds[k]];
            p.isPublic = moduleEntityVisible(mod, p.lower);
        }
        for (size_t k = 0; k < mod.typeIds.size(); ++k) {
            TypeDef& td = types[mod.typeIds[k]];
            bool listedPublic =
                mod.publicNames.find(td.lower) != mod.publicNames.end();
            bool listedPrivate =
                mod.privateNames.find(td.lower) != mod.privateNames.end();
            if (listedPrivate) td.isPublic = false;
            else if (listedPublic) td.isPublic = true;
            else if (mod.defaultPrivate && !td.isPublic) td.isPublic = false;
            else if (mod.defaultPrivate) td.isPublic = false;
        }
    }
}

void Scanner::parseTopLevel(std::vector<Stmt>& stmts) {
    size_t i = 0;
    while (i < stmts.size()) {
        Stmt& st = stmts[i];
        if (st.toks.empty()) {
            ++i;
            continue;
        }
        if (isModuleDefinition(st)) {
            parseModule(stmts, i);
            continue;
        }
        int cs = coreStart(st);
        if (cs < static_cast<int>(st.toks.size()) &&
            isKeyword(st, cs, "program")) {
            parseProgram(stmts, i);
            continue;
        }
        if (looksLikeProcedureStart(st)) {
            parseProcedure(stmts, i, -1, -1, false);
            continue;
        }
        if (cs < static_cast<int>(st.toks.size()) &&
            isKeyword(st, cs, "end")) {
            ++i;
            continue;
        }
        diag("Top-level statement was not recognized as a program unit",
             st.fileId, st.line);
        ++i;
    }
}

} // namespace forscan

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) {
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) {
        // wideToUtf8 converts by explicit length and does not include the
        // terminating NUL in the resulting std::string.
        args.push_back(forscan::wideToUtf8(argv[i]));
    }
    return forscan::runFromArgs(args);
}
#else
int main(int argc, char** argv) {
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) args.push_back(argv[i]);
    return forscan::runFromArgs(args);
}
#endif
