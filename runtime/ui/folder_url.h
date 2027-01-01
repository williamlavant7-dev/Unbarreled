// A folder as a file:// URL, for SDL_OpenURL (Finder, Explorer, the Files app). A space, %, # or ? in its name is
// escaped: left as it is, # and ? end the path there and another folder (or none) opens.
#pragma once
#include <string>

static inline std::string folder_url(const std::string &path) {
    std::string url = "file://";
    if (path.empty() || path[0] != '/') url += "/";  // (Windows: file:///C:/...)
    for (char ch : path) {
        if (ch == '\\') ch = '/';
        if (ch == ' ') url += "%20";
        else if (ch == '%') url += "%25";
        else if (ch == '#') url += "%23";
        else if (ch == '?') url += "%3F";
        else url += ch;
    }
    return url;
}
