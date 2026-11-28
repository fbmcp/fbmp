// Author: Ioannis Brant-Ioannidis

// Glob matching for file names and relative paths.
//
// Supported: '*' (any run of characters), '?' (one character), '[abc]',
// '[a-z]', '[!a]' / '[^a]'. In path mode '*' and '?' stop at '/', and '**'
// crosses folders; "**/" may also match no folder at all. There are no
// escape characters, because '\' is a path separator on Windows. In text,
// '\' is treated as '/'.

#ifndef FBMP_SRC_INPUT_GLOB_H_
#define FBMP_SRC_INPUT_GLOB_H_

#include <string_view>

namespace fbmp::internal {

// Name mode: the whole text is one file name.
bool GlobMatch(std::string_view pattern, std::string_view text,
               bool case_sensitive);

// Path mode.
bool PathGlobMatch(std::string_view pattern, std::string_view text,
                   bool case_sensitive);

}  // namespace fbmp::internal

#endif  // FBMP_SRC_INPUT_GLOB_H_
