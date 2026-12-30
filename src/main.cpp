#include <Geode/Geode.hpp>
#include <Geode/modify/GameLevelManager.hpp>
#include <Geode/modify/LevelSelectLayer.hpp>
#include <Geode/modify/LevelPage.hpp>
#include <Geode/modify/LevelTools.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/FMODAudioEngine.hpp>
#include <Geode/modify/GameStatsManager.hpp>
#include <Geode/modify/EffectGameObject.hpp>
#include <Geode/utils/web.hpp>
#include <Geode/utils/async.hpp>
#include <Geode/utils/base64.hpp>
#include <zlib.h>
#include <algorithm>
#include <vector>
#include <unordered_map>

using namespace geode::prelude;

enum class SpinOffGame {
    Meltdown,
    SubZero
};

struct SubDownLevelInfo {
    int levelID;
    int onlineReplicaID;
    std::string name;
    int stars;
    GJDifficulty difficulty;
    std::string gdlvlFile;
    std::string mp3File;
    int audioTrackID;
    int defaultSongID;
    int insertAfterVanillaID;
    ccColor3B bgColor;
    SpinOffGame game;
};

static const std::vector<SubDownLevelInfo> SUBDOWN_LEVELS = {
    { 1001, 77240636, "The Seven Seas",  1, GJDifficulty::Easy,   "The Seven Seas.gdlvl",  "the_seven_seas.mp3",  101, 1271751,  1, { 180, 35, 25 }, SpinOffGame::Meltdown },
    { 1002, 77240637, "Viking Arena",    2, GJDifficulty::Normal, "Viking Arena.gdlvl",    "viking_arena.mp3",    102, 1271748,  2, { 210, 75, 20 }, SpinOffGame::Meltdown },
    { 1003, 40497540, "Press Start",     4, GJDifficulty::Normal, "Press Start.gdlvl",     "press_start.mp3",     103, 10007241, 4, { 0, 145, 215 }, SpinOffGame::SubZero  },
    { 1004, 77240642, "Airborne Robots", 5, GJDifficulty::Hard,   "Airborne Robots.gdlvl", "airborne_robots.mp3", 104, 1138716,  5, { 225, 110, 15 }, SpinOffGame::Meltdown },
    { 1005, 97485550, "Nock Em",         6, GJDifficulty::Hard,   "Nock Em.gdlvl",         "nock_em.mp3",         105, 782870,   6, { 15, 95, 200 }, SpinOffGame::SubZero  },
    { 1006, 77243258, "Power Trip",      8, GJDifficulty::Harder, "Power Trip.gdlvl",      "power_trip.mp3",      106, 780702,   8, { 45, 50, 185 }, SpinOffGame::SubZero  }
};

static int s_lastPlayedLevelID = 0;
static bool s_runCoinsCollected[4] = { false, false, false, false };
static std::unordered_map<int, std::string> s_levelCache;
static std::unordered_map<int, int> s_songIDCache;
static std::unordered_map<int, bool> s_fetchingLevel;
static std::unordered_map<int, async::TaskHolder<web::WebResponse>> s_activeTasks;

const SubDownLevelInfo* getSubDownInfoByID(int id) {
    for (const auto& info : SUBDOWN_LEVELS) {
        if (info.levelID == id) return &info;
    }
    return nullptr;
}

const SubDownLevelInfo* getSubDownInfoByTrack(int trackID) {
    for (const auto& info : SUBDOWN_LEVELS) {
        if (info.audioTrackID == trackID) return &info;
    }
    return nullptr;
}

int getResolvedSongID(const SubDownLevelInfo& info) {
    auto it = s_songIDCache.find(info.levelID);
    if (it != s_songIDCache.end() && it->second > 0) {
        return it->second;
    }
    int savedSong = Mod::get()->getSavedValue<int>(fmt::format("cached_song_{}", info.levelID), 0);
    if (savedSong > 0) {
        s_songIDCache[info.levelID] = savedSong;
        return savedSong;
    }
    return info.defaultSongID;
}

void triggerSongDownloadIfNeeded(int songID) {
    if (songID <= 0) return;
    if (auto* mdm = MusicDownloadManager::sharedState()) {
        if (!mdm->isSongDownloaded(songID)) {
            mdm->downloadSong(songID);
        }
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

std::string convertCoinsToSecret(std::string levelData) {
    size_t pos = 0;
    while ((pos = levelData.find(",1329,", pos)) != std::string::npos) {
        levelData.replace(pos, 6, ",142,");
        pos += 5;
    }
    return levelData;
}

std::string decompressGzip(const std::vector<uint8_t>& compressed) {
    if (compressed.empty()) return "";
    z_stream strm{};
    strm.next_in = const_cast<Bytef*>(compressed.data());
    strm.avail_in = static_cast<uInt>(compressed.size());

    if (inflateInit2(&strm, 47) != Z_OK) return "";

    std::string out;
    char buffer[65536];
    int ret;
    do {
        strm.next_out = reinterpret_cast<Bytef*>(buffer);
        strm.avail_out = sizeof(buffer);
        ret = inflate(&strm, Z_NO_FLUSH);
        if (ret == Z_STREAM_ERROR || ret == Z_DATA_ERROR || ret == Z_MEM_ERROR) {
            inflateEnd(&strm);
            return "";
        }
        out.append(buffer, sizeof(buffer) - strm.avail_out);
    } while (ret != Z_STREAM_END);

    inflateEnd(&strm);
    return out;
}

std::string extractK4FromXml(const std::string& xml) {
    size_t k4Pos = xml.find("<k>k4</k>");
    if (k4Pos == std::string::npos) return "";
    size_t sStart = xml.find("<s>", k4Pos);
    size_t sEnd = xml.find("</s>", sStart);
    if (sStart == std::string::npos || sEnd == std::string::npos) return "";
    return convertCoinsToSecret(xml.substr(sStart + 3, sEnd - (sStart + 3)));
}

// Optional: reads from user's local mod save directory if they placed .gdlvl files there
std::string loadLocalSaveGdlvl(const std::string& filename) {
    auto path = Mod::get()->getSaveDir() / filename;
    auto readRes = geode::utils::file::readBinary(path);
    if (!readRes) return "";

    const auto& bytes = readRes.unwrap();
    if (bytes.empty()) return "";

    std::string xml = decompressGzip(bytes);
    if (!xml.empty()) {
        std::string k4 = extractK4FromXml(xml);
        if (!k4.empty()) return k4;
    }

    std::string rawText(bytes.begin(), bytes.end());
    if (rawText.find("<k>k4</k>") != std::string::npos) {
        std::string k4 = extractK4FromXml(rawText);
        if (!k4.empty()) return k4;
    }

    while (!rawText.empty() && (
        rawText.back() == '\n' || rawText.back() == '\r' ||
        rawText.back() == ' '   || rawText.back() == '='
    )) {
        rawText.pop_back();
    }

    for (char& ch : rawText) {
        if (ch == '+') ch = '-';
        else if (ch == '/') ch = '_';
    }

    if (auto decoded = base64::decode(rawText, base64::Base64Variant::Url)) {
        std::string unzipped = decompressGzip(decoded.unwrap());
        std::string k4 = extractK4FromXml(unzipped);
        if (!k4.empty()) return k4;
    }
    return "";
}

// Downloads and caches the replica level data and official song ID from Boomlings servers
void fetchLevelFromServer(const SubDownLevelInfo& info, bool notifyUser) {
    int resolvedSong = getResolvedSongID(info);
    triggerSongDownloadIfNeeded(resolvedSong);

    if (s_fetchingLevel[info.levelID]) return;
    s_fetchingLevel[info.levelID] = true;

    if (notifyUser) {
        Notification::create(fmt::format("Downloading {}...", info.name), NotificationIcon::Loading)->show();
    }

    std::string body = fmt::format(
        "secret=Wmfd2893gb7&levelID={}",
        info.onlineReplicaID
    );

    auto req = web::WebRequest();
    req.userAgent("");
    req.bodyString(body);
    req.header("Content-Type", "application/x-www-form-urlencoded");

    int lvlID = info.levelID;
    std::string lvlName = info.name;

    s_activeTasks[lvlID].spawn(
        req.post("https://www.boomlings.com/database/downloadGJLevel22.php"),
        [lvlID, lvlName, notifyUser](web::WebResponse res) {
            s_fetchingLevel[lvlID] = false;
            if (!res.ok()) {
                log::warn("SubDown: Failed to fetch {} from server (HTTP {})", lvlName, res.code());
                if (notifyUser) {
                    Notification::create(fmt::format("Failed to download {}", lvlName), NotificationIcon::Error)->show();
                }
                return;
            }
            auto text = res.string().unwrapOr("");
            if (text.empty() || text == "-1") return;

            std::string firstLevel = text.substr(0, text.find('#'));
            std::vector<std::string> parts;
            size_t start = 0, end = 0;
            while ((end = firstLevel.find(':', start)) != std::string::npos) {
                parts.push_back(firstLevel.substr(start, end - start));
                start = end + 1;
            }
            parts.push_back(firstLevel.substr(start));

            bool parsedLevel = false;
            for (size_t i = 0; i + 1 < parts.size(); i += 2) {
                if (parts[i] == "4" && !parts[i + 1].empty()) {
                    std::string converted = convertCoinsToSecret(parts[i + 1]);
                    s_levelCache[lvlID] = converted;
                    Mod::get()->setSavedValue(fmt::format("cached_lvl_{}", lvlID), converted);
                    parsedLevel = true;
                } else if (parts[i] == "35" && !parts[i + 1].empty()) {
                    if (auto parsedSong = geode::utils::numFromString<int>(parts[i + 1])) {
                        int sid = parsedSong.unwrap();
                        if (sid > 0) {
                            s_songIDCache[lvlID] = sid;
                            Mod::get()->setSavedValue(fmt::format("cached_song_{}", lvlID), sid);
                            triggerSongDownloadIfNeeded(sid);
                        }
                    }
                }
            }

            if (parsedLevel) {
                log::info("SubDown: Cached {} from Boomlings servers", lvlName);
                if (notifyUser) {
                    Notification::create(fmt::format("{} ready to play!", lvlName), NotificationIcon::Success)->show();
                }
            }
        }
    );
}

std::string getLevelString(int levelID, bool notifyIfFetching = false) {
    if (!s_levelCache[levelID].empty()) {
        return s_levelCache[levelID];
    }

    auto mod = Mod::get();
    std::string saved = mod->getSavedValue<std::string>(fmt::format("cached_lvl_{}", levelID), "");
    if (!saved.empty()) {
        s_levelCache[levelID] = saved;
        return saved;
    }

    if (auto* info = getSubDownInfoByID(levelID)) {
        std::string localFile = loadLocalSaveGdlvl(info->gdlvlFile);
        if (!localFile.empty()) {
            s_levelCache[levelID] = localFile;
            mod->setSavedValue(fmt::format("cached_lvl_{}", levelID), localFile);
            return localFile;
        }
        fetchLevelFromServer(*info, notifyIfFetching);
    }
    return "";
}

// Finds audio in Mod Save Dir, Geode Custom Songs folder, Jukebox (fleym.nongd), or GD MusicDownloadManager
std::string resolveAudioPath(const SubDownLevelInfo& info) {
    int activeSongID = getResolvedSongID(info);

    auto saveAudio = Mod::get()->getSaveDir() / info.mp3File;
    if (saveAudio.exists()) {
        return saveAudio.string();
    }

    auto saveSongsSubdir = Mod::get()->getSaveDir() / "songs" / info.mp3File;
    if (saveSongsSubdir.exists()) {
        return saveSongsSubdir.string();
    }

    auto customSong = dirs::getSaveDir() / fmt::format("{}.mp3", activeSongID);
    if (customSong.exists()) {
        return customSong.string();
    }

    // Jukebox's actual mod ID is fleym.nongd
    auto jukeboxDir = dirs::getGeodeDir() / "save" / "fleym.nongd" / "nongs";
    auto jukeboxSongByID = jukeboxDir / fmt::format("{}.mp3", activeSongID);
    if (jukeboxSongByID.exists()) {
        return jukeboxSongByID.string();
    }

    auto jukeboxSongByName = jukeboxDir / info.mp3File;
    if (jukeboxSongByName.exists()) {
        return jukeboxSongByName.string();
    }

    if (auto* mdm = MusicDownloadManager::sharedState()) {
        std::string gdSongPath = mdm->pathForSong(activeSongID);
        if (!gdSongPath.empty()) {
            std::error_code ec;
            if (std::filesystem::exists(std::filesystem::path(gdSongPath), ec) && !ec) {
                return gdSongPath;
            }
        }
    }

    return "";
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

class $modify(SubDownLevelTools, LevelTools) {
    static std::string getAudioFileName(int trackID) {
        if (auto* info = getSubDownInfoByTrack(trackID)) {
            std::string resolved = resolveAudioPath(*info);
            if (!resolved.empty()) return resolved;
        }
        return LevelTools::getAudioFileName(trackID);
    }

    static std::string getAudioTitle(int trackID) {
        if (auto* info = getSubDownInfoByTrack(trackID)) {
            return info->name;
        }
        return LevelTools::getAudioTitle(trackID);
    }

    static std::string nameForArtist(int artistID) {
        if (artistID == 101 || artistID == 102 || artistID == 104) return "F-777";
        if (artistID == 103) return "MDK";
        if (artistID == 105) return "Bossfight";
        if (artistID == 106) return "Boom Kitty";
        return LevelTools::nameForArtist(artistID);
    }

    static int artistForAudio(int trackID) {
        if (trackID >= 101 && trackID <= 106) return trackID;
        return LevelTools::artistForAudio(trackID);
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
                level->m_levelString = getLevelString(levelID, false);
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
        triggerSongDownloadIfNeeded(resolvedSong);

        if (level->m_levelString.empty()) {
            level->m_levelString = getLevelString(id, false);
        }

        std::string spriteName = (info->game == SpinOffGame::Meltdown)
            ? "meltdown_badge.png"_spr
            : "subzero_badge.png"_spr;

        auto sprite = CCSprite::create(spriteName.c_str());
        if (!sprite) return;

        auto winSize = CCDirector::sharedDirector()->getWinSize();
        float maxDim = std::max(sprite->getContentSize().width, sprite->getContentSize().height);
        if (maxDim > 0.f) {
            sprite->setScale(26.f / maxDim);
        }

        sprite->setID("subdown-badge"_spr);
        sprite->setAnchorPoint({ 0.5f, 0.5f });
        sprite->setPosition({ winSize.width / 2.f + 150.f, winSize.height / 2.f + 68.f });
        this->addChild(sprite, 10);
    }

    void onPlay(CCObject* sender) {
        if (m_level) {
            int id = m_level->m_levelID.value();
            if (auto* info = getSubDownInfoByID(id)) {
                int resolvedSong = getResolvedSongID(*info);
                m_level->m_songID = resolvedSong;
                triggerSongDownloadIfNeeded(resolvedSong);

                if (m_level->m_levelString.empty()) {
                    std::string lvlStr = getLevelString(id, true);
                    if (!lvlStr.empty()) {
                        m_level->m_levelString = lvlStr;
                    } else {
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
                    level->m_levelString = getLevelString(id, false);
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
                    std::string resolved = resolveAudioPath(*info);
                    if (!resolved.empty()) {
                        auto* fmod = FMODAudioEngine::sharedEngine();
                        fmod->stopAllMusic(true);
                        fmod->playMusic(resolved, false, 0.0f, 0);
                        return;
                    }
                    triggerSongDownloadIfNeeded(getResolvedSongID(*info));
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
                std::string resolved = resolveAudioPath(*info);
                if (!resolved.empty()) {
                    auto* fmod = FMODAudioEngine::sharedEngine();
                    fmod->stopAllMusic(true);
                    fmod->playMusic(resolved, false, 0.0f, 0);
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
