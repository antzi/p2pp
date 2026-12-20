#ifndef PEERIA_SERVER_LINK_PREVIEW_H
#define PEERIA_SERVER_LINK_PREVIEW_H

#include <map>
#include <mutex>
#include <string>

/* Server-side safe HTTP OpenGraph/oEmbed preview cache and optional yt-dlp
   stream resolver for the Web UI and API. */
class LinkPreviewService {
public:
    explicit LinkPreviewService(const std::string &dataDir, bool enabled);

    bool enabled() const;
    void setEnabled(bool enabled);

    /* Returns a JSON preview object.  If fetch is false and nothing is cached,
       returns an idle state (used only to avoid blocking render calls). */
    std::string previewJson(const std::string &url, bool fetch,
                            std::string &error, bool force = false);
    /* Locate a cached preview thumbnail for GET /api/link-preview/image/<key>. */
    bool imageFile(const std::string &key, std::string &path, std::string &mime,
                   std::string &error) const;
    /* Resolve a video page/direct-media URL to a playable stream URL. */
    bool resolveVideoStream(const std::string &url, std::string &streamUrl,
                            std::string &mediaKind, std::string &title,
                            std::string &error);

private:
    std::string cacheDir() const;
    std::string jsonPath(const std::string &key) const;
    std::string imagePath(const std::string &key) const;
    bool loadCached(const std::string &key, std::string &json) const;
    void saveCached(const std::string &key, const std::string &json) const;
    std::string fetchAndBuildJson(const std::string &url, std::string &error);

    std::string m_dataDir;
    mutable std::mutex m_mutex;
    bool m_enabled = true;
    bool m_allowPrivate = false;
};

#endif
