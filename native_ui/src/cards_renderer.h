#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "icon_cache.h"
#include "image_loader.h"
#include "mini_json.h"

#include <windows.h>
#include <d2d1_1.h>
#include <dwrite_1.h>

#include <string>
#include <vector>

struct CardAction {
    enum class Kind {
        None,
        HardwareControl,
        SpotifyPlay,
        SendCommand,
        OpenUrl,
        CopyText,
        AgyStopTask,
        AgyCloseSession
    };
    Kind kind = Kind::None;

    // HardwareControl
    std::string hwAction; // "volume" | "brightness"
    int hwLevel = 0;
    bool hwHasLevel = false;
    bool hwMuted = false;
    bool hwHasMuted = false;

    // SpotifyPlay
    std::string spotifyId;
    std::string spotifyItemType; // "track" | "album" | "artist" | "playlist"

    // SendCommand / OpenUrl / CopyText
    std::string text;
};

struct CardRenderResources {
    IDWriteFactory* dwriteFactory = nullptr;
    ID2D1SolidColorBrush* brush = nullptr;
    IDWriteTextFormat* titleFormat = nullptr;     // ~17.5pt Bold
    IDWriteTextFormat* bodyFormat = nullptr;      // ~14.5pt SemiBold
    IDWriteTextFormat* captionFormat = nullptr;   // ~12.5pt SemiBold
    IDWriteTextFormat* metricFormat = nullptr;    // ~21pt Bold
    IDWriteTextFormat* heroTempFormat = nullptr;  // ~44pt Light/SemiLight
    AsyncImageCache* imageCache = nullptr;
    IconCache* iconCache = nullptr;
};

class NativeCardHost {
public:
    void clear();
    bool empty() const { return m_cards.empty(); }
    float totalHeight() const { return m_totalHeight; }
    bool isDraggingSlider() const { return m_draggingSliderIdx >= 0; }
    bool isHoveringInteractive() const { return m_hoverHitIdx >= 0; }
    bool hasAnimatedCard(float elapsedTime) const;

    // Parses and appends a dedicated UI card (max 3 per response)
    bool addCardJson(
        const std::string& cardType,
        const std::string& utf8Json,
        float contentWidth,
        const CardRenderResources& res
    );

    // Pre-warms remote artwork / thumbnails / OSM map tiles while response is still polishing
    void prefetchImages(ID2D1DeviceContext* ctx, const CardRenderResources& res) const;

    void relayout(float contentWidth, const CardRenderResources& res);

    void draw(
        ID2D1DeviceContext* ctx,
        const CardRenderResources& res,
        float originX,
        float originY,
        float clipTop,
        float clipBottom,
        float elapsedTime
    ) const;

    // Mouse interactions in card-section-relative coordinates (x: 0..contentWidth, y: 0..totalHeight)
    bool onMouseMove(float relX, float relY, const CardRenderResources& res, CardAction& outAction);
    bool onMouseDown(float relX, float relY, float elapsedTime, const CardRenderResources& res, CardAction& outAction);
    bool onMouseUp(float relX, float relY, const CardRenderResources& res, CardAction& outAction);

private:
    enum class CardKind {
        Weather,
        SystemSlider,
        Location,
        Calendar,
        Gmail,
        SpotifyTracks,
        SpotifyArtist,
        SpotifyAlbums,
        SpotifyPlaylists,
        SpotifyLibraryPlaylists,
        YouTube
    };

    struct WeatherState {
        std::string location;
        double temp = 0.0;
        double tempHigh = 0.0;
        double tempLow = 0.0;
        bool hasHighLow = false;
        std::string unit = "C";
        std::string condition;
        std::string conditionKey;
        bool isDay = true;
    };

    struct SliderState {
        std::string type = "volume"; // "volume" | "brightness"
        int level = 50;
        bool muted = false;
        DWORD lastSendTick = 0;
    };

    struct LocationState {
        double lat = 0.0;
        double lon = 0.0;
        std::string title;
        int zoom = 15;
    };

    struct CalendarEventItem {
        std::string id;
        std::string summary;
        std::string time;
        std::string date;
        std::string weekday;
        std::string dayNumber;
        std::string month;
        std::string location;
        std::string meetLink;
        std::string htmlLink;
        std::string duration;
        bool isAllDay = false;
    };

    struct CalendarConflictItem {
        std::string summary;
        std::string time;
        std::string location;
    };

    struct CalendarState {
        std::string mode = "agenda"; // agenda, created, search, updated, deleted, availability
        std::string label = "Today";
        int count = 0;
        std::vector<CalendarEventItem> events;
        CalendarEventItem singleEvent;
        bool hasSingleEvent = false;
        std::string query;
        std::string oldTime;
        std::string newTime;
        std::string timeWindow;
        bool isFree = true;
        std::vector<CalendarConflictItem> conflicts;
        std::string suggestedSlot;
    };

    struct GmailEmailItem {
        std::string id;
        std::string sender;
        std::string email;
        std::string time;
        std::string subject;
        std::string snippet;
        bool unread = true;
    };

    struct GmailState {
        std::string mode = "unread"; // unread, search, read
        int count = 0;
        std::string subtitle;
        std::string query;
        std::vector<GmailEmailItem> emails;
        // Read mode fields
        std::string id;
        std::string sender;
        std::string email;
        std::string date;
        std::string subject;
        std::string summary;
        std::string avatar;
    };

    struct SpotifyMediaItem {
        std::string id;
        std::string name;
        std::string artist;
        std::string year;
        std::string subtitle;
        std::string meta;
        std::string image;
        std::string spotifyUrl;
        bool explicitFlag = false;
    };

    struct SpotifyState {
        std::string headerTitle;
        std::string itemType = "track"; // track, album, artist, playlist
        bool showShuffle = false;
        bool listOnly = false; // for library list mode (no hero)
        int totalCount = 0;
        std::vector<SpotifyMediaItem> items;
        // Artist hero specific
        bool verified = true;
        std::string artistListeners;
        std::string artistGenres;
        std::string playingId;
    };

    struct YouTubeVideoItem {
        std::string videoId;
        std::string title;
        std::string channel;
        std::string duration;
        std::string views;
        std::string published;
        std::string thumb;
        std::string url;
    };

    struct YouTubeState {
        std::string mode = "search";
        std::string query;
        std::vector<YouTubeVideoItem> videos;
        int activeIdx = 0;
        float copiedUntilTime = -1.0f;
    };

    struct CardEntry {
        CardKind kind = CardKind::Weather;
        WeatherState weather;
        SliderState slider;
        LocationState location;
        CalendarState calendar;
        GmailState gmail;
        SpotifyState spotify;
        YouTubeState youtube;
        float y = 0.0f;
        float height = 0.0f;
    };

    struct HitRegion {
        enum class ActionType {
            SliderTrack,
            SliderMuteToggle,
            MapZoomIn,
            MapZoomOut,
            MapRecenter,
            OpenUrl,
            SendCommand,
            SpotifyPlay,
            YouTubeSelectIdx,
            YouTubePrev,
            YouTubeNext,
            YouTubeCopyLink
        };
        ActionType type = ActionType::OpenUrl;
        int cardIdx = 0;
        int intParam = 0;
        std::string strParam1;
        std::string strParam2;
        D2D1_RECT_F rect{};
        D2D1_RECT_F trackRect{};
    };

    float measureCard(const CardEntry& card, float w, const CardRenderResources& res) const;
    void collectCardHits(int cardIdx, const CardEntry& card, float x, float y, float w, const CardRenderResources& res);

    void drawWeatherCard(ID2D1DeviceContext* ctx, const CardEntry& c, float x, float y, float w, float h, const CardRenderResources& res, float t) const;
    void drawSliderCard(ID2D1DeviceContext* ctx, int cardIdx, const CardEntry& c, float x, float y, float w, float h, const CardRenderResources& res) const;
    void drawLocationCard(ID2D1DeviceContext* ctx, int cardIdx, const CardEntry& c, float x, float y, float w, float h, const CardRenderResources& res, float t) const;
    void drawCalendarCard(ID2D1DeviceContext* ctx, int cardIdx, const CardEntry& c, float x, float y, float w, float h, const CardRenderResources& res) const;
    void drawGmailCard(ID2D1DeviceContext* ctx, int cardIdx, const CardEntry& c, float x, float y, float w, float h, const CardRenderResources& res) const;
    void drawSpotifyTracksCard(ID2D1DeviceContext* ctx, int cardIdx, const CardEntry& c, float x, float y, float w, float h, const CardRenderResources& res, float t) const;
    void drawSpotifyAlbumsCard(ID2D1DeviceContext* ctx, int cardIdx, const CardEntry& c, float x, float y, float w, float h, const CardRenderResources& res, float t) const;
    void drawSpotifyPlaylistsCard(ID2D1DeviceContext* ctx, int cardIdx, const CardEntry& c, float x, float y, float w, float h, const CardRenderResources& res, float t) const;
    void drawSpotifyLibraryCard(ID2D1DeviceContext* ctx, int cardIdx, const CardEntry& c, float x, float y, float w, float h, const CardRenderResources& res, float t) const;
    void drawSpotifyArtistCard(ID2D1DeviceContext* ctx, int cardIdx, const CardEntry& c, float x, float y, float w, float h, const CardRenderResources& res, float t) const;
    void drawYouTubeCard(ID2D1DeviceContext* ctx, int cardIdx, const CardEntry& c, float x, float y, float w, float h, const CardRenderResources& res, float t) const;

    bool updateSliderFromX(float relX, bool forceSend, CardAction& outAction);
    bool isHitHovered(int cardIdx, HitRegion::ActionType type, int intParam = -999, const std::string& str1 = "") const;

    std::vector<CardEntry> m_cards;
    std::vector<HitRegion> m_hits;
    float m_contentWidth = 500.0f;
    float m_totalHeight = 0.0f;
    int m_hoverHitIdx = -1;
    int m_draggingSliderIdx = -1;
};
