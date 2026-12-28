#include "link_preview.h"

#include <cstdio>
#include <string>

static int g_failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { \
    std::fprintf(stderr, "FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__); ++g_failures; } } while (0)

int main()
{
    using namespace peeria::links;
    const std::string text =
        "Look at https://youtu.be/dQw4w9WgXcQ, and https://example.com/a?x=1! "
        "Also http://127.0.0.1/secret and https://rumble.com/v12345-test.html.";
    auto links = extractLinks(text);
    CHECK(links.size() == 3, "extract valid links and skip private IP");
    if (!links.empty()) CHECK(links[0] == "https://youtu.be/dQw4w9WgXcQ", "youtu.be extracted");
    CHECK(links.size() >= 2 && links[1] == "https://example.com/a?x=1", "trailing punctuation stripped");
    CHECK(links.size() >= 3 && links[2].find("rumble.com") != std::string::npos, "rumble link extracted");

    LinkPlatform p;
    CHECK(detectVideoPlatform("https://www.youtube.com/watch?v=dQw4w9WgXcQ", p) &&
          p.id == "youtube" && p.video_id == "dQw4w9WgXcQ", "youtube watch detected");
    CHECK(p.thumbnail_url.find("i.ytimg.com") != std::string::npos, "youtube thumbnail derived");
    CHECK(detectVideoPlatform("https://youtube.com/shorts/abcdefghijk?si=x", p) &&
          p.id == "youtube" && p.video_id == "abcdefghijk", "youtube shorts detected");
    CHECK(detectVideoPlatform("https://rumble.com/v1abc23-title.html", p) &&
          p.id == "rumble" && p.video_id == "v1abc23" &&
          p.oembed_url.find("rumble.com/api/Media/oembed.json") != std::string::npos,
          "rumble detected with oembed endpoint");
    CHECK(detectVideoPlatform("https://www.bitchute.com/video/AbCdEf123/", p) &&
          p.id == "bitchute" && p.video_id == "AbCdEf123", "bitchute detected");
    CHECK(detectVideoPlatform("https://vimeo.com/123456789", p) &&
          p.id == "vimeo" && p.oembed_url.find("vimeo.com/api/oembed") != std::string::npos,
          "vimeo detected with oembed");
    CHECK(detectVideoPlatform("https://peer.example/w/abc123def", p) &&
          p.id == "peertube" && p.api_url.find("/api/v1/videos/") != std::string::npos,
          "peertube detected");
    CHECK(detectVideoPlatform("https://cdn.example/clip%20one.mp4", p) &&
          p.id == "direct" && p.media_kind == "video" && p.direct_media,
          "direct video detected");
    CHECK(detectVideoPlatform("https://cdn.example/song.mp3", p) &&
          p.media_kind == "audio", "direct audio detected");
    CHECK(!detectVideoPlatform("https://example.com/article", p), "plain page not video");

    CHECK(detectVideoPlatform("https://x.com/NASA/status/1234567890123456789?s=20", p) &&
          p.id == "x" && p.social &&
          p.canonical_url == "https://x.com/NASA/status/1234567890123456789" &&
          p.oembed_url.find("publish.x.com/oembed") != std::string::npos &&
          p.oembed_url.find("dnt=true") != std::string::npos &&
          p.embed_url.find("platform.twitter.com/embed/Tweet.html?id=1234567890123456789") != std::string::npos &&
          isApprovedEmbedUrl(p.embed_url), "X status detected with allowlisted embed URL");
    CHECK(detectVideoPlatform("https://mobile.twitter.com/user/status/987654321098765432", p) &&
          p.id == "x" && p.canonical_url == "https://x.com/user/status/987654321098765432",
          "Twitter mobile status canonicalized to X");
    CHECK(detectVideoPlatform("https://www.tiktok.com/@scout/video/6718335390845095173", p) &&
          p.id == "tiktok" && p.social && p.video_id == "6718335390845095173" &&
          p.oembed_url.find("www.tiktok.com/oembed") != std::string::npos &&
          p.embed_url.find("player/v1/6718335390845095173") != std::string::npos &&
          isApprovedEmbedUrl(p.embed_url),
          "TikTok video detected with allowlisted embed URL");
    CHECK(detectVideoPlatform("https://vm.tiktok.com/ZMabc123/", p) &&
          p.id == "tiktok" && p.resolve_redirect, "TikTok short link marked for redirect");
    CHECK(detectVideoPlatform("https://www.instagram.com/reel/AbCdEf123/?igsh=x", p) &&
          p.id == "instagram" && p.social &&
          p.oembed_url.find("instagram_oembed") != std::string::npos &&
          p.embed_url == "https://www.instagram.com/reel/AbCdEf123/embed/" &&
          isApprovedEmbedUrl(p.embed_url),
          "Instagram reel detected with allowlisted embed URL");
    CHECK(detectVideoPlatform("https://www.facebook.com/watch/?v=1234567890", p) &&
          p.id == "facebook" && p.social &&
          p.oembed_url.find("oembed_video") != std::string::npos &&
          p.embed_url.find("www.facebook.com/plugins/video.php?href=") != std::string::npos &&
          p.embed_url.find("show_text=false") != std::string::npos &&
          isApprovedEmbedUrl(p.embed_url),
          "Facebook watch video detected with allowlisted embed URL");
    CHECK(detectVideoPlatform("https://www.facebook.com/example/posts/1234567890", p) &&
          p.id == "facebook" &&
          p.oembed_url.find("oembed_post") != std::string::npos &&
          p.embed_url.find("www.facebook.com/plugins/post.php?href=") != std::string::npos &&
          isApprovedEmbedUrl(p.embed_url),
          "Facebook post detected with allowlisted embed URL");
    CHECK(isApprovedEmbedUrl("https://www.youtube-nocookie.com/embed/abc") &&
          isApprovedEmbedUrl("https://player.vimeo.com/video/123") &&
          isApprovedEmbedUrl("https://www.facebook.com/plugins/page.php?href=x") &&
          !isApprovedEmbedUrl("http://www.youtube-nocookie.com/embed/abc") &&
          !isApprovedEmbedUrl("https://www.youtube-nocookie.com:8443/embed/abc") &&
          !isApprovedEmbedUrl("https://evil.example/embed/abc") &&
          !isApprovedEmbedUrl("https://www.tiktok.com.evil.example/player/v1/x") &&
          !isApprovedEmbedUrl("https://user@www.instagram.com/p/x/embed/") &&
          !isApprovedEmbedUrl("https://peer.example/videos/embed/abc") &&
          approvedEmbedFrameSources().find("https://platform.twitter.com") != std::string::npos &&
          approvedEmbedFrameSources().find("https://www.facebook.com") != std::string::npos,
          "approved embed URL allowlist enforces https provider origins only");

    CHECK(isSafeHttpUrl("https://example.com/path", nullptr), "safe URL accepted");
    CHECK(!isSafeHttpUrl("ftp://example.com/x", nullptr), "ftp rejected");
    CHECK(!isSafeHttpUrl("https://user@example.com/", nullptr), "userinfo rejected");
    CHECK(!isSafeHttpUrl("http://localhost:8787/api", nullptr), "localhost rejected");
    CHECK(!isSafeHttpUrl("http://192.168.1.10/", nullptr), "private IPv4 rejected");
    CHECK(!isSafeHttpUrl("http://[::1]/", nullptr), "loopback IPv6 rejected");
    CHECK(!isSafeHttpUrl("https://example.com:8443/", nullptr), "nonstandard port rejected");
    CHECK(isBlockedAddress("10.0.0.1", nullptr) && isBlockedAddress("fe80::1", nullptr) &&
          !isBlockedAddress("8.8.8.8", nullptr) && !isBlockedAddress("2606:4700:4700::1111", nullptr),
          "private/public address classification");

    LinkPreviewData d;
    CHECK(parseOEmbedJson("https://www.youtube.com/watch?v=dQw4w9WgXcQ",
                          "{\"title\":\"Never Gonna Give You Up\","
                          "\"thumbnail_url\":\"https://i.ytimg.com/vi/dQw4w9WgXcQ/hqdefault.jpg\","
                          "\"provider_name\":\"YouTube\",\"type\":\"video\"}", d),
          "oembed parsed");
    CHECK(d.title == "Never Gonna Give You Up" && d.platform == "youtube" &&
          d.media_kind == "video" && !d.image_url.empty(), "oembed fields");

    LinkPreviewData social;
    CHECK(parseOEmbedJson(
              "https://x.com/NASA/status/1234567890123456789",
              "{\"provider_name\":\"X\",\"author_name\":\"NASA\","
              "\"author_url\":\"https://x.com/NASA\",\"type\":\"rich\","
              "\"provider_url\":\"https://x.com\",\"cache_age\":3153600000,"
              "\"html\":\"<blockquote class=\\\"twitter-tweet\\\"><p>Hello <b>world</b></p></blockquote>\"}",
              social),
          "X oembed parsed");
    CHECK(social.social && social.platform == "x" && social.platform_label == "X" &&
          social.author_name == "NASA" && social.title == "NASA" &&
          social.description == "Hello world" && social.media_kind == "page" &&
          social.cache_age == 3153600000 && social.oembed_type == "rich" &&
          social.embed_url.find("platform.twitter.com/embed/Tweet.html?id=1234567890123456789") !=
              std::string::npos,
          "X oembed extracts attribution, safe blockquote text and allowlisted embed URL");
    LinkPreviewData tiktok;
    CHECK(parseOEmbedJson(
              "https://www.tiktok.com/@scout/video/6718335390845095173",
              "{\"type\":\"video\",\"provider_name\":\"TikTok\","
              "\"embed_product_id\":\"6718335390845095173\","
              "\"html\":\"<iframe src=\\\"https://www.tiktok.com/player/v1/6718335390845095173\\\"></iframe>\"}",
              tiktok),
          "TikTok oembed parsed");
    CHECK(tiktok.social && tiktok.platform == "tiktok" &&
          tiktok.title == "TikTok" && tiktok.media_kind == "page" &&
          tiktok.embed_url.find("player/v1/6718335390845095173") != std::string::npos,
          "TikTok oembed keeps player embed URL and social card kind");

    LinkPreviewData h;
    CHECK(parseHtmlPreview("https://example.com/post",
        "<html><head><title>Fallback</title>"
        "<meta property=\"og:title\" content=\"Hello &amp; World\">"
        "<meta name=\"description\" content=\"A page about things\">"
        "<meta property=\"og:image\" content=\"/img/pic.png\">"
        "<meta property=\"og:site_name\" content=\"Example\">"
        "</head></html>", h), "html metadata parsed");
    CHECK(h.title == "Hello & World" && h.description == "A page about things" &&
          h.image_url == "https://example.com/img/pic.png" && h.site_name == "Example",
          "open graph fields and relative image");
    LinkPreviewData y;
    CHECK(parseHtmlPreview("https://www.youtube.com/watch?v=dQw4w9WgXcQ",
                           "<html><head><meta property=\"og:title\" content=\"Video title\"></head></html>", y),
          "youtube html preview");
    CHECK(y.platform == "youtube" && y.media_kind == "video" &&
          !y.image_url.empty(), "platform thumbnail fallback");

    LinkPreviewData pt;
    CHECK(parsePeerTubeJson("https://peer.example/w/abc123def",
                            "{\"name\":\"Peer video\",\"thumbnailPath\":\"/lazy-static/thumb.jpg\","
                            "\"channel_name\":\"Channel\"}", pt),
          "peertube json parsed");
    CHECK(pt.title == "Peer video" && pt.image_url == "https://peer.example/lazy-static/thumb.jpg",
          "peertube fields");

    CHECK(stripLinksForDisplay("https://www.youtube.com/watch?v=dQw4w9WgXcQ") == "",
          "link-only post text is removed for preview cards");
    CHECK(stripLinksForDisplay("Watch this https://youtu.be/dQw4w9WgXcQ! Nice") ==
              "Watch this! Nice",
          "previewed link removed while prose and punctuation are preserved");
    CHECK(stripLinksForDisplay("First line\nhttps://example.com/a\nSecond line") ==
              "First line\nSecond line",
          "previewed link removed from multiline text without empty lines");
    CHECK(stripLinksForDisplay("Hashtag #tag with no link") ==
              "Hashtag #tag with no link",
          "text without previewed links is unchanged");

    const std::string html = linkifyHtml("Hi <b>https://example.com/x?a=1&b=2</b>.");
    CHECK(html.find("&lt;b&gt;") != std::string::npos &&
          html.find("href=\"https://example.com/x?a=1&amp;b=2\"") != std::string::npos,
          "linkify escapes HTML and wraps URLs");
    CHECK(normalizeUrlForCache("https://Example.com/a?utm_source=x&id=2#frag") ==
              "https://example.com/a?id=2", "cache URL normalization");
    CHECK(urlCacheKey("https://example.com/a?id=1").size() == 64 &&
          urlCacheKey("https://example.com/a?id=1#frag") ==
              urlCacheKey("https://example.com/a?id=1"), "cache key ignores fragment");

    if (g_failures) {
        std::fprintf(stderr, "test_link_preview: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("test_link_preview: all checks passed\n");
    return 0;
}
