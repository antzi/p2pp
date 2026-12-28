#ifndef PEERIA_LINK_PREVIEW_H
#define PEERIA_LINK_PREVIEW_H

#include <cstdint>
#include <string>
#include <vector>

namespace peeria {
namespace links {

struct UrlParts {
    std::string scheme; /* http | https */
    std::string host;   /* lowercase, no brackets for IPv6? kept as-is */
    int port = 0;       /* 0 if default */
    std::string path;
    std::string query;
    std::string fragment;
};

struct LinkPlatform {
    std::string id;          /* youtube, rumble, bitchute, vimeo, ... direct */
    std::string label;       /* human readable: YouTube, Rumble, ... */
    std::string video_id;
    std::string canonical_url;
    std::string thumbnail_url; /* deterministic template if known */
    std::string oembed_url;
    std::string api_url;
    std::string embed_url;
    bool direct_media = false;
    bool social = false;      /* social-network post/page card (not direct media) */
    bool resolve_redirect = false; /* short link must be safely resolved first */
    std::string media_kind;  /* video | audio | page */
};

struct LinkPreviewData {
    std::string url;
    std::string resolved_url;
    std::string host;
    std::string site_name;
    std::string title;
    std::string description;
    std::string image_url;
    std::string favicon_url;
    std::string video_url; /* og:video / twitter player stream if present */
    std::string audio_url;
    std::string media_kind; /* page | video | audio */
    std::string platform;
    std::string platform_label;
    std::string video_id;
    std::string embed_url;
    std::string author_name;
    std::string author_url;
    std::string provider_url;
    std::string oembed_type;
    long long cache_age = 0;
    bool direct_media = false;
    bool social = false;
};

/* Extract http(s) links from arbitrary UTF-8 text. */
std::vector<std::string> extractLinks(const std::string &text,
                                      size_t max_links = 4);

/* Syntax-only URL parsing/validation.  Host/IP reputation checks are done by
   the HTTP fetcher because they need DNS resolution. */
bool parseUrl(const std::string &url, UrlParts &out,
              std::string *error = nullptr);
bool isSafeHttpUrl(const std::string &url, std::string *error = nullptr);

/* Reject localhost/.local names and private/link-local/reserved IP literals.
   Fetchers must also resolve hostnames and apply isBlockedAddress to every
   resolved address and redirect target. */
bool isBlockedHostname(const std::string &host, std::string *reason = nullptr);
bool isBlockedAddress(const std::string &ip, std::string *reason = nullptr);

/* Canonical URL used as cache key (lowercase host, fragment/tracking params
   removed, default port dropped). */
std::string normalizeUrlForCache(const std::string &url);
std::string percentEncode(const std::string &text);
std::string percentDecode(const std::string &text);

/* Escape HTML and turn bare http(s) links into clickable anchors. */
std::string escapeHtml(const std::string &text);
std::string linkifyHtml(const std::string &text);

/* Remove bare http(s) URLs from display text when the same links are shown as
   preview cards in the post/message UI. Preserves surrounding prose,
   punctuation, hashtags and line breaks. */
std::string stripLinksForDisplay(const std::string &text);

/* Detect known video/social platforms / direct media URLs. */
bool detectVideoPlatform(const std::string &url, LinkPlatform &out);
void applyPlatform(LinkPreviewData &out, const LinkPlatform &platform);

/* Official click-to-load embed iframe allowlist used by the Node Web UI CSP
   and provider checks. Only explicit https provider origins are permitted. */
std::string approvedEmbedFrameSources();
bool isApprovedEmbedUrl(const std::string &url);

/* Parse oEmbed/PeerTube JSON and OpenGraph/Twitter/<title> HTML metadata. */
bool parseOEmbedJson(const std::string &url, const std::string &json,
                     LinkPreviewData &out);
bool parsePeerTubeJson(const std::string &url, const std::string &json,
                       LinkPreviewData &out);
bool parseHtmlPreview(const std::string &url, const std::string &html,
                      LinkPreviewData &out);

/* Absolute URL resolution against base. */
std::string resolveUrl(const std::string &base, const std::string &ref);

/* Stable sha256 hex cache key for a URL. */
std::string urlCacheKey(const std::string &url);

} // namespace links
} // namespace peeria

#endif
