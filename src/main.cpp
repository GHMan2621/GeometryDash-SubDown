#include <Geode/Geode.hpp>
#include <Geode/modify/GameLevelManager.hpp>
#include <Geode/modify/LevelSelectLayer.hpp>
#include <Geode/modify/LevelPage.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/FMODAudioEngine.hpp>
#include <Geode/modify/GameStatsManager.hpp>
#include <Geode/modify/EffectGameObject.hpp>
#include <Geode/utils/web.hpp>
#include <Geode/utils/base64.hpp>
#include <zlib.h>
#include <vector>
#include <unordered_map>
#include <unordered_set>

using namespace geode::prelude;

enum class SpinOffGame {
    Meltdown,
    SubZero
};

struct SubDownLevelInfo {
    int levelID;
    int onlineSourceID;
    std::string name;
    int stars;
    GJDifficulty difficulty;
    std::string mp3File;
    int defaultSongID;
    int insertAfterVanillaID;
    ccColor3B bgColor;
    SpinOffGame game;
};

// Zero bundled assets: fetches level data & official song IDs from RobTop's servers on first play
// and caches them locally. Also checks Jukebox's NONG directory and local mod save directory!
static const std::vector<SubDownLevelInfo> SUBDOWN_LEVELS = {
    { 1001, 77240636, "The Seven Seas",  1, GJDifficulty::Easy,   "the_seven_seas.mp3",  1271751,  1, { 180, 35, 25 }, SpinOffGame::Meltdown },
    { 1002, 77240637, "Viking Arena",    2, GJDifficulty::Normal, "viking_arena.mp3",    1271748,  2, { 210, 75, 20 }, SpinOffGame::Meltdown },
    { 1003, 40497540, "Press Start",     4, GJDifficulty::Normal, "press_start.mp3",     10007241, 4, { 0, 145, 215 }, SpinOffGame::SubZero  },
    { 1004, 77240642, "Airborne Robots", 5, GJDifficulty::Hard,   "airborne_robots.mp3", 1138716,  5, { 225, 110, 15 }, SpinOffGame::Meltdown },
    { 1005, 97485550, "Nock Em",         6, GJDifficulty::Hard,   "nock_em.mp3",         782870,   6, { 15, 95, 200 }, SpinOffGame::SubZero  },
    { 1006, 97494141, "Power Trip",      8, GJDifficulty::Harder, "power_trip.mp3",      780702,   8, { 45, 50, 185 }, SpinOffGame::SubZero  }
};

static int s_lastPlayedLevelID = 0;
static bool s_runCoinsCollected[4] = { false, false, false, false };
static std::unordered_map<int, std::string> s_levelStringCache;
static std::unordered_map<int, int> s_levelSongIDCache;
static std::unordered_set<int> s_downloadsInProgress;

const SubDownLevelInfo* getSubDownInfoByID(int id) {
    for (const auto& info : SUBDOWN_LEVELS) {
        if (info.levelID == id) return &info;
    }
    return nullptr;
}

int getResolvedSongID(const SubDownLevelInfo& info) {
    auto it = s_levelSongIDCache.find(info.levelID);
    if (it != s_levelSongIDCache.end() && it->second > 0) {
        return it->second;
    }

    auto songFile = Mod::get()->getSaveDir() / "levels" / fmt::format("{}_song.txt", info.levelID);
    if (songFile.exists()) {
        if (auto res = geode::utils::file::readString(songFile)) {
            if (auto parsed = geode::utils::numFromString<int>(res.unwrap())) {
                int sid = parsed.unwrap();
                if (sid > 0) {
                    s_levelSongIDCache[info.levelID] = sid;
                    return sid;
                }
            }
        }
    }
    return info.defaultSongID;
}

std::optional<std::string> getLocalSongOverridePath(const SubDownLevelInfo& info, int activeSongID) {
    // 1. Check mod's own save directory: .../geode/mods/ghman2621.subdown/songs/<file>.mp3
    auto customSongPath = Mod::get()->getSaveDir() / "songs" / info.mp3File;
    if (customSongPath.exists()) {
        return customSongPath.string();
    }

    // 2. Check Jukebox's NONG directory (if user has Jukebox installed on Android/PC)
    std::error_code ec;
    auto saveStdPath = std::filesystem::path(Mod::get()->getSaveDir().string());
    auto jukeboxDir = saveStdPath.parent_path() / "fleym.nongd" / "nongs";
    if (std::filesystem::exists(jukeboxDir, ec) && !ec) {
        auto jbByName = jukeboxDir / info.mp3File;
        if (std::filesystem::exists(jbByName, ec) && !ec) return jbByName.string();

        if (activeSongID > 0) {
            auto jbByID = jukeboxDir / fmt::format("{}.mp3", activeSongID);
            if (std::filesystem::exists(jbByID, ec) && !ec) return jbByID.string();
        }
        auto jbByDefaultID = jukeboxDir / fmt::format("{}.mp3", info.defaultSongID);
        if (std::filesystem::exists(jbByDefaultID, ec) && !ec) return jbByDefaultID.string();
    }

    // 3. Check GD's standard downloaded song path
    if (activeSongID > 0) {
        if (auto* mdm = MusicDownloadManager::sharedState()) {
            std::string gdSongPath = mdm->pathForSong(activeSongID);
            if (!gdSongPath.empty()) {
                if (std::filesystem::exists(std::filesystem::path(gdSongPath), ec) && !ec) {
                    return gdSongPath;
                }
            }
        }
    }

    return std::nullopt;
}

std::string normalizeLevelString(std::string levelData) {
    size_t pos = 0;
    while ((pos = levelData.find(",1329,", pos)) != std::string::npos) {
        levelData.replace(pos, 6, ",142,");
        pos += 5;
    }
    return levelData;
}

struct ParsedServerLevel {
    std::string levelString;
    int songID = 0;
};

ParsedServerLevel parseLevelFromServerResponse(const std::string& response) {
    ParsedServerLevel result;
    if (response.empty() || response == "-1") return result;

    std::string firstLevel = response.substr(0, response.find('#'));
    size_t pos = 0;
    while (pos < firstLevel.size()) {
        size_t sep1 = firstLevel.find(':', pos);
        if (sep1 == std::string::npos) break;
        std::string key = firstLevel.substr(pos, sep1 - pos);
        size_t sep2 = firstLevel.find(':', sep1 + 1);
        std::string val = (sep2 == std::string::npos)
            ? firstLevel.substr(sep1 + 1)
            : firstLevel.substr(sep1 + 1, sep2 - (sep1 + 1));

        if (key == "4" && !val.empty()) {
            result.levelString = normalizeLevelString(val);
        } else if (key == "35" && !val.empty()) {
            if (auto parsed = geode::utils::numFromString<int>(val)) {
                result.songID = parsed.unwrap();
            }
        }

        if (sep2 == std::string::npos) break;
        pos = sep2 + 1;
    }
    return result;
}

std::string getCachedLevelString(int levelID) {
    auto it = s_levelStringCache.find(levelID);
    if (it != s_levelStringCache.end() && !it->second.empty()) {
        return it->second;
    }

    auto cacheFile = Mod::get()->getSaveDir() / "levels" / fmt::format("{}.txt", levelID);
    if (cacheFile.exists()) {
        if (auto res = geode::utils::file::readString(cacheFile)) {
            std::string data = normalizeLevelString(res.unwrap());
            if (!data.empty()) {
                s_levelStringCache[levelID] = data;
                return data;
            }
        }
    }
    return "";
}

void saveCachedLevelData(int levelID, const std::string& levelString, int songID) {
    if (levelString.empty()) return;
    s_levelStringCache[levelID] = levelString;

    auto levelsDir = Mod::get()->getSaveDir() / "levels";
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(levelsDir.string()), ec);

    auto cacheFile = levelsDir / fmt::format("{}.txt", levelID);
    (void)geode::utils::file::writeString(cacheFile, levelString);

    if (songID > 0) {
        s_levelSongIDCache[levelID] = songID;
        auto songFile = levelsDir / fmt::format("{}_song.txt", levelID);
        (void)geode::utils::file::writeString(songFile, fmt::format("{}", songID));
    }
}

void triggerSongDownloadIfMissing(int songID) {
    if (songID <= 0) return;
    auto* mdm = MusicDownloadManager::sharedState();
    if (!mdm) return;
    if (!mdm->isSongDownloaded(songID)) {
        mdm->downloadSong(songID);
    }
}

void prefetchSubDownLevel(const SubDownLevelInfo& info, bool notifyUser) {
    int resolvedSong = getResolvedSongID(info);
    triggerSongDownloadIfMissing(resolvedSong);

    if (!getCachedLevelString(info.levelID).empty()) return;
    if (s_downloadsInProgress.count(info.levelID)) return;

    s_downloadsInProgress.insert(info.levelID);
    int localID = info.levelID;
    int onlineID = info.onlineSourceID;
    std::string levelName = info.name;

    if (notifyUser) {
        Notification::create(fmt::format("Downloading {}...", levelName), NotificationIcon::Loading)->show();
    }

    web::WebRequest req;
    req.userAgent("");
    req.bodyString(fmt::format("secret=Wmfd2893gb7&levelID={}", onlineID));

    async::spawn(
        req.post("http://www.boomlings.com/database/downloadGJLevel22.php"),
        [localID, levelName, notifyUser](web::WebResponse res) {
            s_downloadsInProgress.erase(localID);
            if (!res.ok()) {
                if (notifyUser) {
                    Notification::create(fmt::format("Failed to download {}", levelName), NotificationIcon::Error)->show();
                }
                return;
            }

            auto textRes = res.string();
            if (!textRes) return;

            auto parsed = parseLevelFromServerResponse(textRes.unwrap());
            if (!parsed.levelString.empty()) {
                saveCachedLevelData(localID, parsed.levelString, parsed.songID);
                if (parsed.songID > 0) {
                    triggerSongDownloadIfMissing(parsed.songID);
                }
                if (notifyUser) {
                    Notification::create(fmt::format("{} ready to play!", levelName), NotificationIcon::Success)->show();
                }
            } else if (notifyUser) {
                Notification::create(fmt::format("Could not parse {}", levelName), NotificationIcon::Error)->show();
            }
        }
    );
}

void prefetchAllMissingLevels() {
    for (const auto& info : SUBDOWN_LEVELS) {
        prefetchSubDownLevel(info, false);
    }
}

bool isSubDownCoinKey(const std::string& key, int& outLevelID, int& outCoinIndex) {
    size_t underscore = key.find('_');
    if (underscore == std::string::npos) return false;
    std::string idPart = key.substr(0, underscore);
    std::string coinPart = key.substr(underscore + 1);
    if (idPart.size() != 4 || coinPart.size() != 1) return false;
    if (idPart[0] != '1' || idPart[1] != '0' || idPart[2] != '0') return false;
    int lvl = idPart[3] - '0';
    int coin = coinPart[0] - '0';
    if (lvl >= 1 && lvl <= 6 && coin >= 1 && coin <= 3) {
        outLevelID = 1000 + lvl;
        outCoinIndex = coin;
        return true;
    }
    return false;
}

int getTotalCollectedSubDownCoins() {
    auto mod = Mod::get();
    int total = 0;
    for (const auto& info : SUBDOWN_LEVELS) {
        for (int c = 1; c <= 3; ++c) {
            if (mod->getSavedValue<bool>(fmt::format("coin_{}_{}", info.levelID, c), false)) {
                total++;
            }
        }
    }
    return total;
}

CCNode* createMeltdownFlameBadge() {
    auto container = CCNode::create();
    container->setContentSize({ 26.f, 26.f });

    auto draw = CCDrawNode::create();
    draw->setPosition({ 13.f, 13.f });

    draw->drawDot({ 0.f, 0.f }, 12.f, { 0.12f, 0.04f, 0.02f, 0.85f });

    CCPoint outerFlame[] = {
        {  0.f,  10.f },
        {  6.f,   2.f },
        {  7.f,  -4.f },
        {  3.f,  -9.f },
        { -3.f,  -9.f },
        { -7.f,  -4.f },
        { -6.f,   2.f }
    };
    draw->drawPolygon(outerFlame, 7, { 1.0f, 0.35f, 0.05f, 1.0f }, 0.8f, { 1.0f, 0.75f, 0.1f, 1.0f });

    CCPoint innerFlame[] = {
        {  0.f,  5.f },
        {  3.5f, -1.f },
        {  2.f, -6.5f },
        { -2.f, -6.5f },
        { -3.5f, -1.f }
    };
    draw->drawPolygon(innerFlame, 5, { 1.0f, 0.92f, 0.25f, 1.0f }, 0.f, { 0.f, 0.f, 0.f, 0.f });

    container->addChild(draw);
    return container;
}

CCNode* createSubZeroSnowflakeBadge() {
    auto container = CCNode::create();
    container->setContentSize({ 26.f, 26.f });

    auto draw = CCDrawNode::create();
    draw->setPosition({ 13.f, 13.f });

    draw->drawDot({ 0.f, 0.f }, 12.f, { 0.02f, 0.10f, 0.22f, 0.85f });

    ccColor4F iceCyan = { 0.45f, 0.92f, 1.0f, 1.0f };
    ccColor4F whiteCore = { 0.92f, 0.98f, 1.0f, 1.0f };

    const float r = 9.0f;
    const float dx = r * 0.866f;
    const float dy = r * 0.5f;

    draw->drawSegment({ 0.f, -r }, { 0.f, r }, 1.3f, iceCyan);
    draw->drawSegment({ -dx, -dy }, { dx, dy }, 1.3f, iceCyan);
    draw->drawSegment({ -dx, dy }, { dx, -dy }, 1.3f, iceCyan);

    draw->drawSegment({ 0.f, 5.5f }, { -2.5f, 7.5f }, 1.0f, whiteCore);
    draw->drawSegment({ 0.f, 5.5f }, {  2.5f, 7.5f }, 1.0f, whiteCore);
    draw->drawSegment({ 0.f, -5.5f }, { -2.5f, -7.5f }, 1.0f, whiteCore);
    draw->drawSegment({ 0.f, -5.5f }, {  2.5f, -7.5f }, 1.0f, whiteCore);

    draw->drawDot({ 0.f, 0.f }, 2.2f, whiteCore);

    container->addChild(draw);
    return container;
}

class $modify(SubDownStatsManager, GameStatsManager) {
    bool hasSecretCoin(char const* key) {
        if (key) {
            int lvlID = 0, coinIdx = 0;
            if (isSubDownCoinKey(key, lvlID, coinIdx)) {
                return Mod::get()->getSavedValue<bool>(fmt::format("coin_{}_{}", lvlID, coinIdx), false);
            }
        }
        return GameStatsManager::hasSecretCoin(key);
    }

    int getStat(char const* key) {
        int val = GameStatsManager::getStat(key);
        if (key && std::string(key) == "8") {
            return val + getTotalCollectedSubDownCoins();
        }
        return val;
    }
};

class $modify(SubDownLevelManager, GameLevelManager) {
    GJGameLevel* getMainLevel(int levelID, bool dontGetLevelString) {
        if (auto* info = getSubDownInfoByID(levelID)) {
            auto level = GJGameLevel::create();
            level->m_levelID = info->levelID;
            level->m_levelName = info->name;
            level->m_stars = info->stars;
            level->m_difficulty = info->difficulty;
            level->m_audioTrack = 0;
            level->m_songID = getResolvedSongID(*info);
            level->m_levelType = GJLevelType::Main;
            level->m_coins = 3;

            auto mod = Mod::get();
            level->m_normalPercent = mod->getSavedValue<int>(fmt::format("normal_{}", levelID), 0);
            level->m_practicePercent = mod->getSavedValue<int>(fmt::format("practice_{}", levelID), 0);

            int collectedCount = 0;
            for (int c = 1; c <= 3; ++c) {
                if (mod->getSavedValue<bool>(fmt::format("coin_{}_{}", levelID, c), false)) {
                    collectedCount++;
                }
            }
            if (collectedCount > 0) {
                level->m_coinsVerified = 1;
            }

            if (!dontGetLevelString) {
                level->m_levelString = getCachedLevelString(levelID);
            }
            return level;
        }
        return GameLevelManager::getMainLevel(levelID, dontGetLevelString);
    }
};

class $modify(SubDownLevelPage, LevelPage) {
    void updateDynamicPage(GJGameLevel* level) {
        LevelPage::updateDynamicPage(level);

        if (auto* oldBadge = this->getChildByID("subdown-badge"_spr)) {
            oldBadge->removeFromParent();
        }

        if (!level) return;
        int id = level->m_levelID.value();
        auto* info = getSubDownInfoByID(id);
        if (!info) return;

        int resolvedSong = getResolvedSongID(*info);
        level->m_songID = resolvedSong;
        triggerSongDownloadIfMissing(resolvedSong);

        if (level->m_levelString.empty()) {
            std::string cached = getCachedLevelString(id);
            if (!cached.empty()) {
                level->m_levelString = cached;
            } else {
                prefetchSubDownLevel(*info, false);
            }
        }

        auto winSize = CCDirector::sharedDirector()->getWinSize();
        CCNode* badge = (info->game == SpinOffGame::Meltdown)
            ? createMeltdownFlameBadge()
            : createSubZeroSnowflakeBadge();

        badge->setID("subdown-badge"_spr);
        badge->setAnchorPoint({ 0.5f, 0.5f });
        badge->setPosition({ winSize.width / 2.f + 150.f, winSize.height / 2.f + 68.f });
        this->addChild(badge, 10);
    }

    void onPlay(CCObject* sender) {
        if (m_level) {
            int id = m_level->m_levelID.value();
            if (auto* info = getSubDownInfoByID(id)) {
                int resolvedSong = getResolvedSongID(*info);
                m_level->m_songID = resolvedSong;
                triggerSongDownloadIfMissing(resolvedSong);

                if (m_level->m_levelString.empty()) {
                    std::string cached = getCachedLevelString(id);
                    if (!cached.empty()) {
                        m_level->m_levelString = cached;
                    } else {
                        prefetchSubDownLevel(*info, true);
                        return;
                    }
                }
            }
        }
        LevelPage::onPlay(sender);
    }
};

class $modify(SubDownLevelSelect, LevelSelectLayer) {
    bool init(int page) {
        if (!LevelSelectLayer::init(page)) return false;

        if (!m_scrollLayer || !m_scrollLayer->m_dynamicObjects) return true;

        prefetchAllMissingLevels();

        auto* glm = GameLevelManager::sharedState();
        auto* list = m_scrollLayer->m_dynamicObjects;
        bool chrono = Mod::get()->getSettingValue<bool>("chronological-order");

        auto newOrder = Ref<CCArray>::adopt(CCArray::create());
        for (auto* obj : CCArrayExt<CCObject*>(list)) {
            newOrder->addObject(obj);
            if (chrono) {
                if (auto* lvl = typeinfo_cast<GJGameLevel*>(obj)) {
                    int vanillaID = lvl->m_levelID.value();
                    for (const auto& sub : SUBDOWN_LEVELS) {
                        if (sub.insertAfterVanillaID == vanillaID) {
                            if (auto* subLvl = glm->getMainLevel(sub.levelID, false)) {
                                newOrder->addObject(subLvl);
                            }
                        }
                    }
                }
            }
        }

        if (!chrono) {
            for (const auto& sub : SUBDOWN_LEVELS) {
                if (auto* subLvl = glm->getMainLevel(sub.levelID, false)) {
                    newOrder->addObject(subLvl);
                }
            }
        }

        list->removeAllObjects();
        list->addObjectsFromArray(newOrder);

        int targetPage = page;
        if (s_lastPlayedLevelID != 0) {
            int idx = 0;
            for (auto* obj : CCArrayExt<CCObject*>(list)) {
                if (auto* lvl = typeinfo_cast<GJGameLevel*>(obj)) {
                    if (lvl->m_levelID.value() == s_lastPlayedLevelID) {
                        targetPage = idx;
                        break;
                    }
                }
                idx++;
            }
            s_lastPlayedLevelID = 0;
        }

        m_scrollLayer->updatePages();
        m_scrollLayer->moveToPage(targetPage);

        return true;
    }

    ccColor3B colorForPage(int page) {
        if (m_scrollLayer && m_scrollLayer->m_dynamicObjects) {
            auto* list = m_scrollLayer->m_dynamicObjects;
            int count = list->count();
            if (count > 0) {
                int wrapped = ((page % count) + count) % count;
                if (auto* lvl = typeinfo_cast<GJGameLevel*>(list->objectAtIndex(wrapped))) {
                    int id = lvl->m_levelID.value();
                    if (auto* info = getSubDownInfoByID(id)) {
                        return info->bgColor;
                    }
                    if (id >= 1 && id <= 22) {
                        return LevelSelectLayer::colorForPage(id - 1);
                    }
                }
            }
        }
        return LevelSelectLayer::colorForPage(page);
    }
};

class $modify(SubDownPlayLayer, PlayLayer) {
    bool init(GJGameLevel* level, bool dontCreateObjects) {
        s_runCoinsCollected[1] = false;
        s_runCoinsCollected[2] = false;
        s_runCoinsCollected[3] = false;

        if (level) {
            int id = level->m_levelID.value();
            s_lastPlayedLevelID = id;
            if (auto* info = getSubDownInfoByID(id)) {
                level->m_songID = getResolvedSongID(*info);
                if (level->m_levelString.empty()) {
                    level->m_levelString = getCachedLevelString(id);
                }
            }
        }
        return PlayLayer::init(level, dontCreateObjects);
    }

    void pickupItem(EffectGameObject* obj) {
        PlayLayer::pickupItem(obj);
        if (!m_level || !obj || m_isPracticeMode) return;
        int id = m_level->m_levelID.value();
        if (getSubDownInfoByID(id) && obj->m_objectID == 142) {
            int coinNum = obj->m_secretCoinID;
            if (coinNum >= 1 && coinNum <= 3) {
                s_runCoinsCollected[coinNum] = true;
            }
        }
    }

    void resetLevel() {
        s_runCoinsCollected[1] = false;
        s_runCoinsCollected[2] = false;
        s_runCoinsCollected[3] = false;
        PlayLayer::resetLevel();
    }

    void startMusic() {
        if (m_level) {
            int id = m_level->m_levelID.value();
            if (auto* info = getSubDownInfoByID(id)) {
                bool practiceSync = Mod::get()->getSettingValue<bool>("practice-music-sync");
                if (!m_isPracticeMode || practiceSync) {
                    int activeSongID = getResolvedSongID(*info);
                    if (auto localPath = getLocalSongOverridePath(*info, activeSongID)) {
                        auto* fmod = FMODAudioEngine::sharedEngine();
                        fmod->stopAllMusic(true);
                        fmod->playMusic(*localPath, false, 0.0f, 0);
                        return;
                    }
                    triggerSongDownloadIfMissing(activeSongID);
                }
            }
        }
        PlayLayer::startMusic();
    }

    void togglePracticeMode(bool practice) {
        PlayLayer::togglePracticeMode(practice);
        if (!m_level) return;
        int id = m_level->m_levelID.value();
        if (auto* info = getSubDownInfoByID(id)) {
            bool practiceSync = Mod::get()->getSettingValue<bool>("practice-music-sync");
            if (practice && practiceSync) {
                int activeSongID = getResolvedSongID(*info);
                if (auto localPath = getLocalSongOverridePath(*info, activeSongID)) {
                    auto* fmod = FMODAudioEngine::sharedEngine();
                    fmod->stopAllMusic(true);
                    fmod->playMusic(*localPath, false, 0.0f, 0);
                }
            }
        }
    }

    void levelComplete() {
        PlayLayer::levelComplete();
        if (!m_level) return;
        int id = m_level->m_levelID.value();
        if (auto* info = getSubDownInfoByID(id)) {
            auto mod = Mod::get();
            if (!m_isPracticeMode) {
                bool firstClear = mod->getSavedValue<int>(fmt::format("normal_{}", id), 0) < 100;
                mod->setSavedValue(fmt::format("normal_{}", id), 100);

                for (int c = 1; c <= 3; ++c) {
                    if (s_runCoinsCollected[c]) {
                        mod->setSavedValue(fmt::format("coin_{}_{}", id, c), true);
                    }
                }

                bool rewardsEnabled = mod->getSettingValue<bool>("completion-rewards");
                if (rewardsEnabled && firstClear) {
                    int bonusOrbs = info->stars * 50;
                    int bonusDiamonds = info->stars * 5;
                    if (auto* gsm = GameStatsManager::sharedState()) {
                        gsm->incrementStat("14", bonusOrbs);
                        gsm->incrementStat("13", bonusDiamonds);
                    }
                    if (auto* rewardLayer = CurrencyRewardLayer::create(bonusOrbs, 0, bonusDiamonds, 0, CurrencySpriteType::Orb, 0, CurrencySpriteType::Diamond, 0, { 0.f, 0.f }, CurrencyRewardType::Default, 0.f, 1.0f)) {
                        this->addChild(rewardLayer, 100);
                    }
                }
            } else {
                mod->setSavedValue(fmt::format("practice_{}", id), 100);
            }
        }
    }

    void destroyPlayer(PlayerObject* player, GameObject* obj) {
        int id = m_level ? m_level->m_levelID.value() : 0;
        int pct = getCurrentPercentInt();
        PlayLayer::destroyPlayer(player, obj);

        if (getSubDownInfoByID(id)) {
            auto mod = Mod::get();
            std::string key = m_isPracticeMode
                ? fmt::format("practice_{}", id)
                : fmt::format("normal_{}", id);
            int prev = mod->getSavedValue<int>(key, 0);
            if (pct > prev) {
                mod->setSavedValue(key, pct);
            }
        }
    }
};
