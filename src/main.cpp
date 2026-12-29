#include <Geode/Geode.hpp>
#include <Geode/modify/GameLevelManager.hpp>
#include <Geode/modify/LevelSelectLayer.hpp>
#include <Geode/modify/LevelPage.hpp>
#include <Geode/modify/LevelTools.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/FMODAudioEngine.hpp>
#include <Geode/modify/GameStatsManager.hpp>
#include <Geode/modify/EffectGameObject.hpp>
#include <Geode/utils/base64.hpp>
#include <zlib.h>
#include <fstream>
#include <vector>
#include <unordered_map>

using namespace geode::prelude;

enum class SpinOffGame {
    Meltdown,
    SubZero
};

struct SubDownLevelInfo {
    int levelID;
    std::string name;
    int stars;
    GJDifficulty difficulty;
    std::string gdlvlFile;
    std::string mp3File;
    int audioTrackID;
    int insertAfterVanillaID;
    ccColor3B bgColor;
    SpinOffGame game;
};

static const std::vector<SubDownLevelInfo> SUBDOWN_LEVELS = {
    { 1001, "The Seven Seas",  1, GJDifficulty::Easy,   "The Seven Seas.gdlvl",  "the_seven_seas.mp3",  101, 1, { 180, 35, 25 }, SpinOffGame::Meltdown },
    { 1002, "Viking Arena",    2, GJDifficulty::Normal, "Viking Arena.gdlvl",    "viking_arena.mp3",    102, 2, { 210, 75, 20 }, SpinOffGame::Meltdown },
    { 1003, "Press Start",     4, GJDifficulty::Normal, "Press Start.gdlvl",     "press_start.mp3",     103, 4, { 0, 145, 215 }, SpinOffGame::SubZero  },
    { 1004, "Airborne Robots", 5, GJDifficulty::Hard,   "Airborne Robots.gdlvl", "airborne_robots.mp3", 104, 5, { 225, 110, 15 }, SpinOffGame::Meltdown },
    { 1005, "Nock Em",         6, GJDifficulty::Hard,   "Nock Em.gdlvl",         "nock_em.mp3",         105, 6, { 15, 95, 200 }, SpinOffGame::SubZero  },
    { 1006, "Power Trip",      8, GJDifficulty::Harder, "Power Trip.gdlvl",      "power_trip.mp3",      106, 8, { 45, 50, 185 }, SpinOffGame::SubZero  }
};

static int s_lastPlayedLevelID = 0;
static bool s_runCoinsCollected[4] = { false, false, false, false };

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

    std::string levelData = xml.substr(sStart + 3, sEnd - (sStart + 3));

    size_t pos = 0;
    while ((pos = levelData.find(",1329,", pos)) != std::string::npos) {
        levelData.replace(pos, 6, ",142,");
        pos += 5;
    }
    return levelData;
}

std::string loadLevelStringFromGdlvl(const std::string& filename) {
    auto path = Mod::get()->getResourcesDir() / filename;
    std::ifstream file(path.string(), std::ios::binary | std::ios::ate);
    if (!file.is_open()) {
        log::error("SubDown: Could not open {}", path.string());
        return "";
    }

    std::streamsize size = file.tellg();
    file.seekg(0, std::ios::beg);
    std::vector<uint8_t> bytes(size);
    if (!file.read(reinterpret_cast<char*>(bytes.data()), size)) return "";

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
        rawText.back() == ' '  || rawText.back() == '='
    )) {
        rawText.pop_back();
    }

    for (char& ch : rawText) {
        if (ch == '+') ch = '-';
        else if (ch == '/') ch = '_';
    }

    auto decoded = base64::decode(rawText, base64::Base64Variant::Url);
    if (decoded.isOk()) {
        std::string unzipped = decompressGzip(decoded.unwrap());
        std::string k4 = extractK4FromXml(unzipped);
        if (!k4.empty()) {
            return k4;
        }
    }

    log::error("SubDown: Failed to decode {}", filename);
    return "";
}

std::string getCachedLevelString(int levelID) {
    static std::unordered_map<int, std::string> cache;
    if (cache.find(levelID) == cache.end() || cache[levelID].empty()) {
        if (auto* info = getSubDownInfoByID(levelID)) {
            cache[levelID] = loadLevelStringFromGdlvl(info->gdlvlFile);
        }
    }
    return cache[levelID];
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
            auto fullPath = Mod::get()->getResourcesDir() / info->mp3File;
            return fullPath.string();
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
            level->m_audioTrack = info->audioTrackID;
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

            level->m_levelString = getCachedLevelString(levelID);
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

        auto winSize = CCDirector::sharedDirector()->getWinSize();
        CCNode* badge = (info->game == SpinOffGame::Meltdown)
            ? createMeltdownFlameBadge()
            : createSubZeroSnowflakeBadge();

        badge->setID("subdown-badge"_spr);
        badge->setAnchorPoint({ 0.5f, 0.5f });
        badge->setPosition({ winSize.width / 2.f + 150.f, winSize.height / 2.f + 68.f });
        this->addChild(badge, 10);
    }
};

class $modify(SubDownLevelSelect, LevelSelectLayer) {
    bool init(int page) {
        if (!LevelSelectLayer::init(page)) return false;

        if (!m_scrollLayer || !m_scrollLayer->m_dynamicObjects) return true;

        auto* glm = GameLevelManager::sharedState();
        auto* list = m_scrollLayer->m_dynamicObjects;
        bool chrono = Mod::get()->getSettingValue<bool>("chronological-order");

        CCArray* newOrder = CCArray::create();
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

        // If Chronological Star Order is turned OFF, append all 6 SubDown levels after Dash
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
            if (getSubDownInfoByID(id) && level->m_levelString.empty()) {
                level->m_levelString = getCachedLevelString(id);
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
                    auto fullPath = (Mod::get()->getResourcesDir() / info->mp3File).string();
                    auto* fmod = FMODAudioEngine::sharedEngine();
                    fmod->stopAllMusic(true);
                    fmod->playMusic(fullPath, false, 0.0f, 0);
                    return;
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
                auto fullPath = (Mod::get()->getResourcesDir() / info->mp3File).string();
                auto* fmod = FMODAudioEngine::sharedEngine();
                fmod->stopAllMusic(true);
                fmod->playMusic(fullPath, false, 0.0f, 0);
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

                // Trigger celebratory reward popup & bonus orbs/diamonds on first clear or 18-coin sweep
                bool rewardsEnabled = mod->getSettingValue<bool>("completion-rewards");
                if (rewardsEnabled && firstClear) {
                    int bonusOrbs = info->stars * 50;
                    int bonusDiamonds = info->stars * 5;
                    if (auto* gsm = GameStatsManager::sharedState()) {
                        gsm->incrementStat("14", bonusOrbs);     // Mana Orbs
                        gsm->incrementStat("13", bonusDiamonds); // Diamonds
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
