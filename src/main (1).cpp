#include <Geode/Geode.hpp>
#include <Geode/modify/GameLevelManager.hpp>
#include <Geode/modify/LevelSelectLayer.hpp>
#include <Geode/modify/LevelTools.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/utils/base64.hpp>
#include <zlib.h>
#include <fstream>
#include <vector>
#include <unordered_map>

using namespace geode::prelude;

struct SubDownLevelInfo {
    int levelID;
    std::string name;
    int stars;
    GJDifficulty difficulty;
    std::string gdlvlFile;
    std::string mp3File;
    int audioTrackID;
    int insertAfterVanillaID;
};

static const std::vector<SubDownLevelInfo> SUBDOWN_LEVELS = {
    { 1001, "The Seven Seas",  1, GJDifficulty::Easy,   "The Seven Seas.gdlvl",  "the_seven_seas.mp3",  101, 1 },
    { 1002, "Viking Arena",    2, GJDifficulty::Normal, "Viking Arena.gdlvl",    "viking_arena.mp3",    102, 2 },
    { 1003, "Press Start",     4, GJDifficulty::Normal, "Press Start.gdlvl",     "press_start.mp3",     103, 4 },
    { 1004, "Airborne Robots", 5, GJDifficulty::Hard,   "Airborne Robots.gdlvl", "airborne_robots.mp3", 104, 5 },
    { 1005, "Nock Em",         6, GJDifficulty::Hard,   "Nock Em.gdlvl",         "nock_em.mp3",         105, 6 },
    { 1006, "Power Trip",      8, GJDifficulty::Harder, "Power Trip.gdlvl",      "power_trip.mp3",      106, 8 }
};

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

std::string decompressGzip(const std::vector<uint8_t>& compressed) {
    if (compressed.empty()) return "";
    z_stream strm{};
    strm.next_in = const_cast<Bytef*>(compressed.data());
    strm.avail_in = static_cast<uInt>(compressed.size());

    // 47 = 32 (auto-detect gzip or zlib header) + 15 (max window bits)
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

    // Convert User Coins (1329) to Official Secret Coins (142)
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

    // Case 1: Raw binary gzip/zlib
    std::string xml = decompressGzip(bytes);
    if (!xml.empty()) {
        std::string k4 = extractK4FromXml(xml);
        if (!k4.empty()) return k4;
    }

    // Case 2: Plain XML text
    std::string rawText(bytes.begin(), bytes.end());
    if (rawText.find("<k>k4</k>") != std::string::npos) {
        std::string k4 = extractK4FromXml(rawText);
        if (!k4.empty()) return k4;
    }

    // Case 3: Base64Url with '=' padding (like H4sI...==)
    std::string cleanB64;
    cleanB64.reserve(rawText.size());
    for (char c : rawText) {
        if (c == '\n' || c == '\r' || c == ' ' || c == '\t' || c == '=') continue;
        if (c == '-') cleanB64.push_back('+');
        else if (c == '_') cleanB64.push_back('/');
        else cleanB64.push_back(c);
    }
    while (cleanB64.size() % 4 != 0) {
        cleanB64.push_back('=');
    }

    auto decoded = base64::decode(cleanB64, base64::Base64Variant::Normal);
    if (decoded.isOk()) {
        std::string unzipped = decompressGzip(decoded.unwrap());
        std::string k4 = extractK4FromXml(unzipped);
        if (!k4.empty()) {
            log::info("SubDown: Loaded {} ({} chars)", filename, k4.size());
            return k4;
        }
    }

    log::error("SubDown: Failed to parse level string from {}", filename);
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

            for (int c = 1; c <= 3; ++c) {
                bool collected = mod->getSavedValue<bool>(fmt::format("coin_{}_{}", levelID, c), false);
                if (collected) {
                    level->m_coinsVerified = 1;
                }
            }

            level->m_levelString = getCachedLevelString(levelID);
            return level;
        }
        return GameLevelManager::getMainLevel(levelID, dontGetLevelString);
    }
};

class $modify(SubDownLevelSelect, LevelSelectLayer) {
    bool init(int page) {
        if (!LevelSelectLayer::init(page)) return false;

        if (!m_scrollLayer || !m_scrollLayer->m_dynamicObjects) return true;

        auto* glm = GameLevelManager::sharedState();
        auto* list = m_scrollLayer->m_dynamicObjects;

        CCArray* newOrder = CCArray::create();
        for (auto* obj : CCArrayExt<CCObject*>(list)) {
            newOrder->addObject(obj);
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

        list->removeAllObjects();
        list->addObjectsFromArray(newOrder);

        m_scrollLayer->updatePages();
        m_scrollLayer->moveToPage(page);

        return true;
    }
};

class $modify(SubDownPlayLayer, PlayLayer) {
    bool init(GJGameLevel* level, bool useReplay, bool dontCreateObjects) {
        if (level) {
            int id = level->m_levelID.value();
            if (getSubDownInfoByID(id) && level->m_levelString.empty()) {
                level->m_levelString = getCachedLevelString(id);
            }
        }
        return PlayLayer::init(level, useReplay, dontCreateObjects);
    }

    void startMusic() {
        if (m_level) {
            int id = m_level->m_levelID.value();
            if (auto* info = getSubDownInfoByID(id)) {
                auto fullPath = (Mod::get()->getResourcesDir() / info->mp3File).string();
                auto* fmod = FMODAudioEngine::sharedEngine();
                fmod->stopAllMusic(true);
                fmod->playMusic(fullPath, false, 0.0f, 0);
                return;
            }
        }
        PlayLayer::startMusic();
    }

    void levelComplete() {
        PlayLayer::levelComplete();
        if (!m_level) return;
        int id = m_level->m_levelID.value();
        if (getSubDownInfoByID(id)) {
            auto mod = Mod::get();
            if (!m_isPracticeMode) {
                mod->setSavedValue(fmt::format("normal_{}", id), 100);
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
