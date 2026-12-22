#pragma once

#include <cctype>
#include <cstddef>
#include <fstream>
#include <iterator>
#include <string>

namespace prodsrc {

inline std::string projectRoot() {
#ifdef QOH99_PRODUCTION_SOURCE_ROOT
    return QOH99_PRODUCTION_SOURCE_ROOT;
#else
    const std::string here = __FILE__;
    const std::size_t at = here.rfind("src");
    return at == std::string::npos ? std::string{} : here.substr(0, at);
#endif
}

inline bool identifierChar(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_';
}

inline std::size_t skipLiteral(const std::string& s, std::size_t i) {
    const std::size_t n = s.size();
    const char c = s[i];
    if (c == 'R' && i + 1 < n && s[i + 1] == '"'
        && (i == 0 || !identifierChar(s[i - 1]) || s[i - 1] == 'u'
            || s[i - 1] == 'U' || s[i - 1] == 'L' || s[i - 1] == '8')) {
        const std::size_t open = s.find('(', i + 2);
        if (open != std::string::npos && open - (i + 2) <= 16u) {
            const std::string close =
                ")" + s.substr(i + 2, open - (i + 2)) + "\"";
            const std::size_t end = s.find(close, open + 1);
            return end == std::string::npos ? n : end + close.size();
        }
    }
    if (c != '"' && c != '\'') return i;
    if (c == '\'' && i > 0 && i + 1 < n
        && std::isalnum(static_cast<unsigned char>(s[i - 1])) != 0
        && std::isalnum(static_cast<unsigned char>(s[i + 1])) != 0)
        return i;
    std::size_t j = i + 1;
    while (j < n && s[j] != c && s[j] != '\n')
        j += (s[j] == '\\' && j + 1 < n) ? 2 : 1;
    return j < n ? j + 1 : n;
}

inline std::string withoutComments(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    const std::size_t n = s.size();
    std::size_t lineStart = 0;
    bool lineHadComment = false;
    const auto endLine = [&]() {
        std::size_t last = out.size();
        while (last > lineStart
               && (out[last - 1] == ' ' || out[last - 1] == '\t'))
            --last;
        if (lineHadComment) out.resize(last);
        if (lineHadComment && last == lineStart) {
            lineHadComment = false;
            return;
        }
        out.push_back('\n');
        lineStart = out.size();
        lineHadComment = false;
    };
    std::size_t i = 0;
    while (i < n) {
        const char c = s[i];
        if (c == '\n') {
            endLine();
            ++i;
            continue;
        }
        if (c == '/' && i + 1 < n && s[i + 1] == '/') {
            lineHadComment = true;
            while (i < n && s[i] != '\n') {
                if (s[i] == '\\' && i + 1 < n && s[i + 1] == '\n') ++i;
                ++i;
            }
            continue;
        }
        if (c == '/' && i + 1 < n && s[i + 1] == '*') {
            lineHadComment = true;
            const std::size_t close = s.find("*/", i + 2);
            i = close == std::string::npos ? n : close + 2;
            if (!out.empty() && i < n && identifierChar(out.back())
                && identifierChar(s[i]))
                out.push_back(' ');
            continue;
        }
        const std::size_t literalEnd = skipLiteral(s, i);
        if (literalEnd != i) {
            out.append(s, i, literalEnd - i);
            i = literalEnd;
            continue;
        }
        out.push_back(c);
        ++i;
    }
    return out;
}

inline std::string readRaw(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    std::string text((std::istreambuf_iterator<char>(file)),
                     std::istreambuf_iterator<char>());
    std::string normalized;
    normalized.reserve(text.size());
    for (const char c : text)
        if (c != '\r') normalized.push_back(c);
    return normalized;
}

inline bool isCFamilyPath(const std::string& path) {
    static const char* const kExtensions[] = {
        ".c", ".cpp", ".h", ".hpp", ".inl", ".inc",
    };
    for (const char* extension : kExtensions) {
        const std::string ext = extension;
        if (path.size() >= ext.size()
            && path.compare(path.size() - ext.size(), ext.size(), ext) == 0)
            return true;
    }
    return false;
}

inline std::string readCode(const std::string& path) {
    const std::string raw = readRaw(path);
    return isCFamilyPath(path) ? withoutComments(raw) : raw;
}

inline std::string readProjectSource(const char* relativePath) {
    return readCode(projectRoot() + relativePath);
}

inline std::string readWorkspaceSource(const char* relativePath) {
    return readCode(projectRoot() + relativePath);
}

inline std::string sourceSlice(const std::string& source,
                               const char* beginMarker,
                               const char* endMarker) {
    const std::size_t begin = source.find(beginMarker);
    if (begin == std::string::npos) return {};
    const std::size_t end = source.find(endMarker, begin);
    if (end == std::string::npos || end <= begin) return {};
    return source.substr(begin, end - begin);
}

inline std::size_t matchingBraceEnd(const std::string& s, std::size_t open) {
    const std::size_t n = s.size();
    int depth = 0;
    std::size_t i = open;
    while (i < n) {
        const char c = s[i];
        if (c == '/' && i + 1 < n && s[i + 1] == '/') {
            while (i < n && s[i] != '\n') ++i;
            continue;
        }
        if (c == '/' && i + 1 < n && s[i + 1] == '*') {
            const std::size_t close = s.find("*/", i + 2);
            if (close == std::string::npos) return std::string::npos;
            i = close + 2;
            continue;
        }
        const std::size_t literalEnd = skipLiteral(s, i);
        if (literalEnd != i) {
            i = literalEnd;
            continue;
        }
        if (c == '{') ++depth;
        if (c == '}' && --depth == 0) return i + 1;
        ++i;
    }
    return std::string::npos;
}

inline std::string bracedBlock(const std::string& source,
                               const char* marker) {
    const std::size_t n = source.size();
    const std::size_t markerLength = std::char_traits<char>::length(marker);
    if (markerLength == 0) return {};
    for (std::size_t at = source.find(marker); at != std::string::npos;
         at = source.find(marker, at + markerLength)) {
        int parens = 0;
        std::size_t i = at;
        std::size_t open = std::string::npos;
        while (i < n) {
            const char c = source[i];
            if (c == '/' && i + 1 < n && source[i + 1] == '/') {
                while (i < n && source[i] != '\n') ++i;
                continue;
            }
            if (c == '/' && i + 1 < n && source[i + 1] == '*') {
                const std::size_t close = source.find("*/", i + 2);
                i = close == std::string::npos ? n : close + 2;
                continue;
            }
            const std::size_t literalEnd = skipLiteral(source, i);
            if (literalEnd != i) {
                i = literalEnd;
                continue;
            }
            if (c == '(') ++parens;
            if (c == ')') --parens;
            if (parens <= 0 && c == ';') break;
            if (parens <= 0 && c == '{') {
                open = i;
                break;
            }
            ++i;
        }
        if (open == std::string::npos) continue;
        const std::size_t end = matchingBraceEnd(source, open);
        if (end == std::string::npos) return {};
        return source.substr(at, end - at);
    }
    return {};
}

inline std::string functionBody(const std::string& source,
                                const char* signature) {
    return bracedBlock(source, signature);
}

inline bool checkBefore(const std::string& text, const char* first,
                        const char* second) {
    const std::size_t a = text.find(first);
    const std::size_t b = text.find(second);
    return a != std::string::npos && b != std::string::npos && a < b;
}

inline std::string withoutWhitespace(const std::string& source) {
    std::string result;
    result.reserve(source.size());
    for (const unsigned char byte : source)
        if (std::isspace(byte) == 0) result.push_back(static_cast<char>(byte));
    return result;
}

inline std::size_t countOccurrences(const std::string& source,
                                    const char* needle) {
    const std::string what = needle;
    if (what.empty()) return 0;
    std::size_t count = 0;
    for (std::size_t at = source.find(what); at != std::string::npos;
         at = source.find(what, at + what.size()))
        ++count;
    return count;
}

}
