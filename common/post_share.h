#ifndef PEERIA_POST_SHARE_H
#define PEERIA_POST_SHARE_H

#include <string>

namespace peeria {
namespace share {

constexpr const char *kPeeriaDownloadUrl = "https://peeria.social/download";

/* External sharing is allowed only for unrestricted posts. Restricted or
   unknown audience policies are blocked. */
bool isPostExternallyShareable(const std::string &commentPolicy);

/* Build the portable text used by OS share sheets / copy actions. */
std::string buildPostShareText(const std::string &authorName,
                               const std::string &authorPkHex,
                               const std::string &postText,
                               const std::string &timestampText,
                               const std::string &postId,
                               const std::string &downloadUrl = kPeeriaDownloadUrl);

} // namespace share
} // namespace peeria

#endif
