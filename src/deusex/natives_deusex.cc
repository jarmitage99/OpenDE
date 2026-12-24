#include "core/config.h"
#include "core/objects.h"
#include "core/random.h"
#include "core/vm.h"
#include "deusex/deusex.h"
#include "engine/actor.h"
#include "engine/latent.h"
#include "engine/net.h"
#include "engine/props_consys.h"
#include "engine/props_deusex.h"
#include "engine/resources.h"
#include "engine/savegame.h"
#include "engine/world.h"
#include "extension/windows.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <random>
#include <unordered_map>

namespace dx {
    namespace {
        struct DeusExState {
            UObject* missionList = nullptr;
            UObject* mission = nullptr;
            UObject* levelInfo = nullptr;
            std::unordered_map<UObject*, int32_t> conversationRadii;
        };

        DeusExState& state()
        {
            static DeusExState instance;
            return instance;
        }

        UObject* createObject(const char* path, UObject* outer)
        {
            UClass* cls = objects::findClass(path);
            if (!cls) {
                std::fprintf(stderr, "missing class %s\n", path);
                return nullptr;
            }
            return objects::newObject(cls, outer ? outer : objects::packageObject(Name("Transient")), Name(), 0);
        }

        uint8_t* field(UObject* object, const char* name)
        {
            if (!object) {
                return nullptr;
            }
            static std::unordered_map<const char*, Name> names;
            auto it = names.find(name);
            if (it == names.end()) {
                it = names.emplace(name, Name(name)).first;
            }
            return object->propertyAddress(it->second);
        }

        UObject* objectField(UObject* object, const char* name)
        {
            uint8_t* address = field(object, name);
            return address ? *reinterpret_cast<UObject**>(address) : nullptr;
        }

        std::string stringField(UObject* object, const char* name)
        {
            uint8_t* address = field(object, name);
            return address ? *reinterpret_cast<std::string*>(address) : std::string();
        }

        void bindConversations(UObject* self)
        {
            UObject* mission = state().mission;
            UClass* listItemClass = objects::findClass("ConSys.ConListItem");
            UObject* head = nullptr;
            for (UObject* item = objectField(self, "ConListItems"); item; item = objectField(item, "Next")) {
                UObject* bound = objectField(item, "con");
                if (bound && conversation::ownerRefCount(bound) > 0) {
                    conversation::ownerRefCount(bound)--;
                }
            }
            if (mission && listItemClass) {
                std::string names[2] = { stringField(self, "BindName"), stringField(self, "BarkBindName") };
                if (iequals(names[0], names[1])) {
                    names[1].clear();
                }
                for (const std::string& bindName : names) {
                    if (bindName.empty()) {
                        continue;
                    }
                    for (UObject* item = objectField(mission, "conversations"); item; item = objectField(item, "Next")) {
                        UObject* conversation = objectField(item, "ConObject");
                        if (!conversation) {
                            continue;
                        }
                        objects::ensureLoaded(conversation);
                        if (!iequals(stringField(conversation, "conOwnerName"), bindName)) {
                            continue;
                        }
                        conversation::ownerRefCount(conversation)++;
                        UObject* entry = objects::newObject(listItemClass, objects::packageObject(Name("Transient")), Name(), RF_Transient);
                        *reinterpret_cast<UObject**>(field(entry, "con")) = conversation;
                        *reinterpret_cast<UObject**>(field(entry, "Next")) = head;
                        head = entry;
                    }
                }
            }
            uint8_t* list = field(self, "ConListItems");
            if (list) {
                *reinterpret_cast<UObject**>(list) = head;
            }
        }

        void nativeConBindEvents(UObject* self, Frame& stack, void*)
        {
            vm::finish(stack);
            bindConversations(self);
        }

        uint8_t allianceType(UObject* self, Name alliance)
        {
            uint8_t result = 1;
            static const Name nameAlliancesEx("AlliancesEx");
            UProperty* property = self->cls->findProperty(nameAlliancesEx);
            if (property && property->structType) {
                UStruct* layout = property->structType;
                static const Name nameAllianceName("AllianceName");
                UProperty* nameProperty = layout->findProperty(nameAllianceName);
                static const Name nameAllianceLevel("AllianceLevel");
                UProperty* levelProperty = layout->findProperty(nameAllianceLevel);
                static const Name nameAgitationLevel("AgitationLevel");
                UProperty* agitationProperty = layout->findProperty(nameAgitationLevel);
                for (int32_t i = 0; i < property->arrayDim; i++) {
                    uint8_t* entry = self->data + property->offset + static_cast<size_t>(i) * property->elementSize();
                    if (*reinterpret_cast<Name*>(entry + nameProperty->offset) != alliance) {
                        continue;
                    }
                    float level = *reinterpret_cast<float*>(entry + levelProperty->offset);
                    float agitation = *reinterpret_cast<float*>(entry + agitationProperty->offset);
                    if (level < 0 || agitation >= 1.0f) {
                        result = 2;
                    } else if (level > 0) {
                        result = 0;
                    }
                    break;
                }
            }
            if (scriptedpawn::bLikesNeutral(self) && result == 1) {
                result = 0;
            }
            if (scriptedpawn::bReverseAlliances(self)) {
                if (result == 0) {
                    return 2;
                }
                if (result == 2) {
                    return 0;
                }
            }
            return result;
        }

        uint8_t pawnAllianceType(UObject* self, UObject* other)
        {
            UClass* scripted = engineClasses().scriptedPawn;
            if (other && scripted && other->isA(scripted)) {
                if (allianceType(other, pawn::Alliance(self)) == 2) {
                    return 2;
                }
            }
            return other ? allianceType(self, pawn::Alliance(other)) : 1;
        }

        void nativeGetAllianceType(UObject* self, Frame& stack, void* result)
        {
            Name alliance = vm::get<Name>(stack);
            vm::finish(stack);
            vm::ret<uint8_t>(result, allianceType(self, alliance));
        }

        void nativeGetPawnAllianceType(UObject* self, Frame& stack, void* result)
        {
            UObject* other = vm::get<UObject*>(stack);
            vm::finish(stack);
            vm::ret<uint8_t>(result, pawnAllianceType(self, other));
        }

        void nativeIsValidEnemy(UObject* self, Frame& stack, void* result)
        {
            UObject* enemy = vm::get<UObject*>(stack);
            bool checkAlliance = vm::getBoolOpt(stack, true);
            vm::finish(stack);
            bool valid = enemy && enemy != self && !enemy->destroyed && isPawn(enemy) && pawn::Health(enemy) > 0 && !actor::bDeleteMe(enemy);
            if (valid) {
                uint8_t* detectable = field(enemy, "bDetectable");
                if (detectable && !*reinterpret_cast<uint32_t*>(detectable)) {
                    valid = false;
                }
                uint8_t* ignore = field(enemy, "bIgnore");
                if (ignore && *reinterpret_cast<uint32_t*>(ignore)) {
                    valid = false;
                }
            }
            if (valid && checkAlliance) {
                valid = pawnAllianceType(self, enemy) == 2;
            }
            vm::retBool(result, valid);
        }

        void nativeAddCarcass(UObject* self, Frame& stack, void*)
        {
            Name carcass = vm::get<Name>(stack);
            vm::finish(stack);
            int32_t& count = scriptedpawn::NumCarcasses(self);
            for (int32_t i = 0; i < count; i++) {
                if (scriptedpawn::Carcasses(self, i) == carcass) {
                    return;
                }
            }
            if (count < 4) {
                scriptedpawn::Carcasses(self, count) = carcass;
                count++;
            }
        }

        void nativeHaveSeenCarcass(UObject* self, Frame& stack, void* result)
        {
            Name carcass = vm::get<Name>(stack);
            vm::finish(stack);
            bool seen = false;
            for (int32_t i = 0; i < scriptedpawn::NumCarcasses(self); i++) {
                if (scriptedpawn::Carcasses(self, i) == carcass) {
                    seen = true;
                }
            }
            vm::retBool(result, seen);
        }

        void nativeCreateObject(Frame& stack, void* result, const char* path, UObject* outer)
        {
            vm::finish(stack);
            vm::ret<UObject*>(result, createObject(path, outer));
        }

        void nativeCreateDumpLocation(UObject* self, Frame& stack, void* result)
        {
            nativeCreateObject(stack, result, "DeusEx.DumpLocation", self);
        }

        void nativeCreateDataVaultImageNote(UObject* self, Frame& stack, void* result)
        {
            nativeCreateObject(stack, result, "DeusEx.DataVaultImageNote", self);
        }

        void nativeCreateGameDirectory(UObject* self, Frame& stack, void* result)
        {
            nativeCreateObject(stack, result, "DeusEx.GameDirectory", self);
        }

        void nativeCreateLog(UObject* self, Frame& stack, void* result)
        {
            nativeCreateObject(stack, result, "DeusEx.DeusExLog", self);
        }

        void nativeCreateHistoryEvent(UObject* self, Frame& stack, void* result)
        {
            nativeCreateObject(stack, result, "ConSys.ConHistoryEvent", self);
        }

        void nativeCreateHistory(UObject* self, Frame& stack, void* result)
        {
            nativeCreateObject(stack, result, "ConSys.ConHistory", self);
        }

        void nativeSetBoolFlagFromString(UObject* self, Frame& stack, void* result)
        {
            std::string flagName = vm::get<std::string>(stack);
            bool value = vm::getBool(stack);
            vm::finish(stack);
            Name flag(flagName);
            UObject* flagBase = objectField(self, "FlagBase");
            if (flagBase) {
                vm::Call call(flagBase, Name("SetBool"));
                if (call.valid()) {
                    call.n(flag).b(value).run();
                }
            }
            vm::ret<Name>(result, flag);
        }

        void nativeGetDeusExVersion(UObject*, Frame& stack, void* result)
        {
            vm::finish(stack);
            Ini manifest;
            manifest.load(objects::gameRoot() / "System" / "Manifest.ini");
            std::string product = manifest.get("Setup", "MasterProduct").value_or("");
            if (manifest.get(product, "Version").value_or("") == "1002f_DEMO") {
                vm::ret<std::string>(result, "Mon Jun 12 11:43:26 2000 v1.002f_DEMO");
            } else {
                vm::ret<std::string>(result, "Mon Mar 19 12:06:14 2001 v1.112fm");
            }
        }

        void nativeSaveGame(UObject*, Frame& stack, void*)
        {
            int32_t index = vm::get<int32_t>(stack);
            std::string description = vm::getOpt<std::string>(stack, std::string());
            vm::finish(stack);
            if (World::current) {
                savegame::saveGame(*World::current, index, description);
            }
        }

        void nativeDeleteSaveGameFiles(UObject*, Frame& stack, void*)
        {
            std::string directory = vm::getOpt<std::string>(stack, std::string());
            vm::finish(stack);
            if (directory.empty()) {
                savegame::deleteCurrent();
                return;
            }
            std::filesystem::path target = std::filesystem::path(directory).lexically_normal();
            std::filesystem::path root = savegame::saveRoot().lexically_normal();
            auto mismatch = std::mismatch(root.begin(), root.end(), target.begin(), target.end());
            if (mismatch.first == root.end() && target != root) {
                std::error_code error;
                std::filesystem::remove_all(target, error);
            }
        }

        struct DirectoryListing {
            uint8_t type = 0;
            std::string filter;
            std::vector<std::string> entries;
        };

        std::unordered_map<UObject*, DirectoryListing>& listings()
        {
            static std::unordered_map<UObject*, DirectoryListing> instance;
            return instance;
        }

        int32_t clampToInt(uint64_t value)
        {
            return value > static_cast<uint64_t>(INT_MAX) ? INT_MAX : static_cast<int32_t>(value);
        }

        void nativeGetGameDirectory(UObject* self, Frame& stack, void*)
        {
            vm::finish(stack);
            DirectoryListing& listing = listings()[self];
            listing.entries.clear();
            if (listing.type == 1) {
                for (int32_t index : savegame::slotIndices()) {
                    listing.entries.push_back(savegame::slotDirectory(index).filename().string());
                }
                return;
            }
            std::filesystem::path maps = objects::gameRoot() / "Maps";
            if (!std::filesystem::is_directory(maps)) {
                return;
            }
            std::string filter = listing.filter;
            filter.erase(std::remove(filter.begin(), filter.end(), '*'), filter.end());
            for (const auto& entry : std::filesystem::directory_iterator(maps)) {
                std::string name = entry.path().filename().string();
                if (filter.empty() || name.find(filter) != std::string::npos) {
                    listing.entries.push_back(name);
                }
            }
            std::sort(listing.entries.begin(), listing.entries.end());
        }

        void nativeGetNewSaveFileIndex(UObject*, Frame& stack, void* result)
        {
            vm::finish(stack);
            vm::ret<int32_t>(result, savegame::newSlotIndex());
        }

        void nativeGenerateNewSaveFilename(UObject*, Frame& stack, void* result)
        {
            int32_t index = vm::getOpt<int32_t>(stack, 0);
            vm::finish(stack);
            vm::ret<std::string>(result, savegame::slotDirectory(index > 0 ? index : savegame::newSlotIndex()).string());
        }

        void nativeGetDirCount(UObject* self, Frame& stack, void* result)
        {
            vm::finish(stack);
            vm::ret<int32_t>(result, static_cast<int32_t>(listings()[self].entries.size()));
        }

        void nativeGetDirFilename(UObject* self, Frame& stack, void* result)
        {
            int32_t index = vm::get<int32_t>(stack);
            vm::finish(stack);
            const std::vector<std::string>& entries = listings()[self].entries;
            vm::ret<std::string>(result, index >= 0 && static_cast<size_t>(index) < entries.size() ? entries[static_cast<size_t>(index)] : std::string());
        }

        void nativeSetDirType(UObject* self, Frame& stack, void*)
        {
            uint8_t type = vm::get<uint8_t>(stack);
            vm::finish(stack);
            listings()[self].type = type;
            gamedirectory::gameDirectoryType(self) = type;
        }

        void nativeSetDirFilter(UObject* self, Frame& stack, void*)
        {
            std::string filter = vm::get<std::string>(stack);
            vm::finish(stack);
            listings()[self].filter = filter;
            gamedirectory::currentFilter(self) = filter;
        }

        void nativeGetSaveInfo(UObject*, Frame& stack, void* result)
        {
            int32_t index = vm::get<int32_t>(stack);
            vm::finish(stack);
            vm::ret<UObject*>(result, savegame::readSaveInfo(index));
        }

        void nativeGetSaveInfoFromDirectoryIndex(UObject* self, Frame& stack, void* result)
        {
            int32_t index = vm::get<int32_t>(stack);
            vm::finish(stack);
            const std::vector<std::string>& entries = listings()[self].entries;
            UObject* info = nullptr;
            if (index >= 0 && static_cast<size_t>(index) < entries.size() && entries[static_cast<size_t>(index)].size() > 4) {
                info = savegame::readSaveInfo(std::atoi(entries[static_cast<size_t>(index)].c_str() + 4));
            }
            vm::ret<UObject*>(result, info);
        }

        void nativeGetTempSaveInfo(UObject* self, Frame& stack, void* result)
        {
            vm::finish(stack);
            UObject*& temporary = gamedirectory::tempSaveInfo(self);
            if (!temporary) {
                temporary = createObject("DeusEx.DeusExSaveInfo", nullptr);
            }
            vm::ret<UObject*>(result, temporary);
        }

        void nativeGetSaveFreeSpace(UObject*, Frame& stack, void* result)
        {
            vm::finish(stack);
            std::error_code error;
            std::filesystem::space_info space = std::filesystem::space(savegame::saveRoot(), error);
            vm::ret<int32_t>(result, error ? 0 : clampToInt(space.available / 1024));
        }

        void nativeGetSaveDirectorySize(UObject*, Frame& stack, void* result)
        {
            int32_t index = vm::get<int32_t>(stack);
            vm::finish(stack);
            vm::ret<int32_t>(result, clampToInt(savegame::slotSize(index) / 1024));
        }

        void nativeUnloadTexture(UObject*, Frame& stack, void*)
        {
            vm::get<UObject*>(stack);
            vm::finish(stack);
        }

        void nativeUpdateTimeStamp(UObject* self, Frame& stack, void*)
        {
            vm::finish(stack);
            std::time_t now = std::time(nullptr);
            std::tm local = *std::localtime(&now);
            auto set = [self](const char* name, int32_t value) {
                uint8_t* address = field(self, name);
                if (address) {
                    *reinterpret_cast<int32_t*>(address) = value;
                }
            };
            set("Year", local.tm_year + 1900);
            set("Month", local.tm_mon + 1);
            set("Day", local.tm_mday);
            set("Hour", local.tm_hour);
            set("Minute", local.tm_min);
            set("Second", local.tm_sec);
        }

        void nativeZeroInt(UObject*, Frame& stack, void* result)
        {
            while (*stack.code != vm::EX_EndFunctionParms) {
                stack.step(stack.object, nullptr);
            }
            vm::finish(stack);
            vm::ret<int32_t>(result, 0);
        }

        void nativeFalse(UObject*, Frame& stack, void* result)
        {
            while (*stack.code != vm::EX_EndFunctionParms) {
                stack.step(stack.object, nullptr);
            }
            vm::finish(stack);
            vm::retBool(result, false);
        }

        void nativeEmptyString(UObject*, Frame& stack, void* result)
        {
            while (*stack.code != vm::EX_EndFunctionParms) {
                stack.step(stack.object, nullptr);
            }
            vm::finish(stack);
            vm::ret<std::string>(result, std::string());
        }

        float particleRandom()
        {
            static std::mt19937 engine(4242);
            static uint32_t engineGeneration = randomGeneration();
            seededStream(engine, engineGeneration, 4242);
            return std::uniform_real_distribution<float>(0.0f, 1.0f)(engine);
        }

        struct ElementLayout {
            UProperty* array = nullptr;
            std::unordered_map<std::string, size_t> members;

            uint8_t* element(UObject* object, int32_t index) const
            {
                return object->data + array->offset + static_cast<size_t>(index) * array->elementSize();
            }

            template <typename T>
            T& at(UObject* object, int32_t index, const char* member) const
            {
                return *reinterpret_cast<T*>(element(object, index) + members.at(member));
            }
        };

        const ElementLayout& elementLayout(UObject* object, const char* arrayName)
        {
            static std::unordered_map<UClass*, std::unordered_map<std::string, ElementLayout>> cache;
            ElementLayout& layout = cache[object->cls][arrayName];
            if (!layout.array) {
                layout.array = object->cls->findProperty(Name(arrayName));
                for (UProperty* member : layout.array->structType->properties) {
                    layout.members[member->name.str()] = member->offset;
                }
            }
            return layout;
        }

        void deleteParticle(UObject* iterator, int32_t index)
        {
            const ElementLayout& particles = elementLayout(iterator, "Particles");
            if (index >= 0 && index < particles.array->arrayDim && particles.at<uint32_t>(iterator, index, "bActive")) {
                particles.at<uint32_t>(iterator, index, "bActive") = 0;
                particleiterator::nextFreeParticle(iterator) = index;
            }
        }

        void nativeUpdateParticles(UObject* self, Frame& stack, void*)
        {
            float deltaTime = vm::get<float>(stack);
            vm::finish(stack);
            const ElementLayout& particles = elementLayout(self, "Particles");
            bool noneActive = true;
            float ownerLifeSpan = particleiterator::OwnerLifeSpan(self);
            float ownerDrawScale = particleiterator::OwnerDrawScale(self);
            for (int32_t i = 0; i < particles.array->arrayDim; i++) {
                if (!particles.at<uint32_t>(self, i, "bActive")) {
                    continue;
                }
                float& lifeSpan = particles.at<float>(self, i, "LifeSpan");
                if (lifeSpan > 0) {
                    lifeSpan -= deltaTime;
                    if (lifeSpan <= 0) {
                        lifeSpan = -1.0f;
                    }
                }
                if (lifeSpan < 0) {
                    deleteParticle(self, i);
                    continue;
                }
                noneActive = false;
                const Vector& initVel = particles.at<Vector>(self, i, "initVel");
                Vector& velocity = particles.at<Vector>(self, i, "Velocity");
                velocity.x = (initVel.x + 2.0f) - particleRandom() * 5.0f;
                velocity.y = (initVel.y + 2.0f) - particleRandom() * 5.0f;
                if (particleiterator::bOwnerUsesGravity(self)) {
                    velocity.z = velocity.z + deltaTime * particleiterator::OwnerZoneGravity(self) * 0.2f;
                } else {
                    velocity.z = initVel.z + (particleRandom() * 0.2f + 0.9f) * ((ownerLifeSpan - lifeSpan) * particleiterator::OwnerRiseRate(self));
                }
                float& drawScale = particles.at<float>(self, i, "DrawScale");
                if (particleiterator::bOwnerScales(self)) {
                    drawScale = std::clamp((ownerLifeSpan - lifeSpan + 1.0f) * ownerDrawScale, 0.01f, 3.0f);
                } else {
                    drawScale = ownerDrawScale;
                }
                particles.at<float>(self, i, "ScaleGlow") = particleiterator::bOwnerFades(self) ? lifeSpan / ownerLifeSpan : 1.0f;
                Vector& location = particles.at<Vector>(self, i, "Location");
                location = location + velocity * deltaTime;
            }
            if (UObject* proxy = particleiterator::proxy(self)) {
                actor::bHidden(proxy) = noneActive ? 1 : 0;
            }
        }

        UObject* particleCurrentItem(World& world, UObject* iterator, int32_t index)
        {
            const ElementLayout& particles = elementLayout(iterator, "Particles");
            UObject* proxy = particleiterator::proxy(iterator);
            if (proxy && index >= 0 && index < particles.array->arrayDim && particles.at<uint32_t>(iterator, index, "bActive")) {
                actor::DrawScale(proxy) = particles.at<float>(iterator, index, "DrawScale");
                actor::ScaleGlow(proxy) = particles.at<float>(iterator, index, "ScaleGlow");
                if (world.farMoveActor(proxy, particles.at<Vector>(iterator, index, "Location"), false, false)) {
                    return proxy;
                }
                deleteParticle(iterator, index);
            }
            return iterator->outer;
        }

        UObject* laserCurrentItem(World& world, UObject* iterator, int32_t index, int32_t maxItems)
        {
            UObject* proxy = *reinterpret_cast<UObject**>(field(iterator, "proxy"));
            if (!proxy) {
                return iterator->outer;
            }
            const ElementLayout& beams = elementLayout(iterator, "Beams");
            int32_t end = 0;
            int32_t selected = 0;
            for (int32_t b = 0; b < beams.array->arrayDim; b++) {
                if (beams.at<uint32_t>(iterator, b, "bActive")) {
                    end += beams.at<int32_t>(iterator, b, "numSegments");
                    if (index < end) {
                        selected = b;
                        break;
                    }
                }
            }
            int32_t segments = beams.at<int32_t>(iterator, selected, "numSegments");
            float t = std::clamp(1.0f - static_cast<float>(end - index) / static_cast<float>(segments), 0.0f, 1.0f);
            Rotator rotation = beams.at<Rotator>(iterator, selected, "Rotation");
            Vector point = beams.at<Vector>(iterator, selected, "Location") + rotationVector(rotation) * (t * beams.at<float>(iterator, selected, "Length"));
            Vector& prevLoc = *reinterpret_cast<Vector*>(field(iterator, "prevLoc"));
            Vector& prevRand = *reinterpret_cast<Vector*>(field(iterator, "prevRand"));
            if (*reinterpret_cast<uint32_t*>(field(iterator, "bRandomBeam"))) {
                Vector v;
                do {
                    v = { 2.0f * particleRandom() - 1.0f, 2.0f * particleRandom() - 1.0f, 2.0f * particleRandom() - 1.0f };
                } while (v.sizeSquared() > 1.0f);
                Vector n = v / v.size();
                point = point + n + prevRand;
                Vector q = (point - prevLoc) + point;
                rotation = vectorRotation(prevLoc - q);
                prevLoc = q;
                prevRand = n;
            }
            CheckResult hit;
            world.farMoveActor(proxy, point, false, false);
            world.moveActor(proxy, {}, rotation, hit, false, false, false, false);
            Vector& savedLoc = *reinterpret_cast<Vector*>(field(iterator, "savedLoc"));
            Rotator& savedRot = *reinterpret_cast<Rotator*>(field(iterator, "savedRot"));
            int32_t& nextItem = *reinterpret_cast<int32_t*>(field(iterator, "nextItem"));
            if (savedLoc == actor::Location(iterator->outer) && static_cast<float>(nextItem) / static_cast<float>(maxItems) > particleRandom()) {
                savedLoc = point;
                savedRot = rotation;
            }
            if (++nextItem == maxItems) {
                world.farMoveActor(proxy, savedLoc, false, false);
                world.moveActor(proxy, {}, savedRot, hit, false, false, false, false);
            }
            return proxy;
        }

        void nativeNothing(UObject*, Frame& stack, void*)
        {
            while (*stack.code != vm::EX_EndFunctionParms) {
                stack.step(stack.object, nullptr);
            }
            vm::finish(stack);
        }

        void nativeGenerateSaveFilename(UObject*, Frame& stack, void* result)
        {
            int32_t index = vm::getOpt<int32_t>(stack, 0);
            vm::finish(stack);
            vm::ret<std::string>(result, savegame::slotDirectory(index).string());
        }

        bool vanillaFixes = false;

        void linkConversations()
        {
            UObject* mission = state().mission;
            if (!mission) {
                return;
            }
            for (UObject* item = objectField(mission, "conversations"); item; item = objectField(item, "Next")) {
                UObject* conversation = objectField(item, "ConObject");
                if (!conversation) {
                    continue;
                }
                objects::ensureLoaded(conversation);
                conversation::ownerRefCount(conversation) = 0;
                conversation::lastPlayedTime(conversation) = 0;
                int32_t& radius = conversation::radiusDistance(conversation);
                radius = state().conversationRadii.emplace(conversation, radius).first->second;
                uint8_t* eventList = field(conversation, "eventList");
                if (!eventList) {
                    continue;
                }
                UObject*& head = *reinterpret_cast<UObject**>(eventList);
                auto isComment = [](UObject* event) {
                    if (!event) {
                        return false;
                    }
                    uint8_t* type = field(event, "eventType");
                    return type && *type == 17;
                };
                while (head && isComment(head)) {
                    head = objectField(head, "nextEvent");
                }
                for (UObject* event = head; event; event = objectField(event, "nextEvent")) {
                    objects::ensureLoaded(event);
                    uint8_t* next = field(event, "nextEvent");
                    while (next && isComment(*reinterpret_cast<UObject**>(next))) {
                        *reinterpret_cast<UObject**>(next) = objectField(*reinterpret_cast<UObject**>(next), "nextEvent");
                    }
                    uint8_t* giveObject = field(event, "giveObject");
                    uint8_t* checkObject = field(event, "checkObject");
                    uint8_t* objectName = field(event, "ObjectName");
                    if (!objectName) {
                        continue;
                    }
                    std::string className = *reinterpret_cast<std::string*>(objectName);
                    if (className.empty()) {
                        continue;
                    }
                    if (vanillaFixes && className == "AugmentationUpgrade") {
                        className = "AugmentationUpgradeCannister";
                    }
                    UClass* cls = className.rfind("NK_", 0) == 0 ? nullptr : objects::findClass("DeusEx." + className);
                    if (giveObject) {
                        *reinterpret_cast<UObject**>(giveObject) = cls;
                    }
                    if (checkObject) {
                        *reinterpret_cast<UObject**>(checkObject) = cls;
                    }
                }
            }
        }

        void applyMatchSpeed(World& world)
        {
            static std::unordered_map<UClass*, std::pair<float, float>> baseSpeeds;
            float speed = 1.0f;
            std::string option = world.urlOption("Speed");
            if (world.netMode != NM_Standalone && !option.empty()) {
                speed = std::clamp(static_cast<float>(std::atof(option.c_str())) / 100.0f, 0.5f, 2.0f);
            }
            UClass* human = objects::findClass("DeusEx.Human");
            for (UObject* object : objects::all()) {
                UClass* cls = cast<UClass>(object);
                if (!cls || !cls->defaultObject || !cls->isChildOf(human)) {
                    continue;
                }
                float* ground = reinterpret_cast<float*>(cls->defaultObject->propertyAddress(Name("mpGroundSpeed")));
                float* water = reinterpret_cast<float*>(cls->defaultObject->propertyAddress(Name("mpWaterSpeed")));
                const std::pair<float, float>& base = baseSpeeds.try_emplace(cls, *ground, *water).first->second;
                *ground = base.first * speed;
                *water = base.second * speed;
            }
        }

        bool callBool(vm::Call& call)
        {
            call.run();
            return call.returnValue() && *reinterpret_cast<uint32_t*>(call.returnValue()) != 0;
        }

        void nativeIncapacitatedTakeDamage(UObject* self, Frame& stack, void*)
        {
            int32_t damage = vm::get<int32_t>(stack);
            UObject* instigatedBy = vm::get<UObject*>(stack);
            Vector hitLocation = vm::get<Vector>(stack);
            Vector momentum = vm::get<Vector>(stack);
            Name damageType = vm::get<Name>(stack);
            vm::finish(stack);
            static const Name nameTakeDamageBase("TakeDamageBase");
            vm::Call(self, nameTakeDamageBase).i(damage).obj(instigatedBy).v(hitLocation).v(momentum).n(damageType).b(true).run();
        }

        void nativeIncapacitatedReactToInjury(UObject* self, Frame& stack, void*)
        {
            UObject* instigatedBy = vm::get<UObject*>(stack);
            Name damageType = vm::get<Name>(stack);
            uint8_t hitPos = vm::get<uint8_t>(stack);
            vm::finish(stack);
            static const Name nameTearGas("TearGas");
            static const Name nameHalonGas("HalonGas");
            static const Name nameStunned("Stunned");
            if (damageType == nameTearGas || damageType == nameHalonGas || damageType == nameStunned || pawn::Health(self) <= 0) {
                return;
            }
            if (instigatedBy && (scriptedpawn::bLookingForInjury(self) || scriptedpawn::bLookingForIndirectInjury(self))) {
                static const Name nameShouldReact("ShouldReactToInjuryType");
                static const Name nameIncreaseAgitation("IncreaseAgitation");
                static const Name nameIncreaseFear("IncreaseFear");
                static const Name nameSetEnemy("SetEnemy");
                static const Name nameSetDistressTimer("SetDistressTimer");
                static const Name nameSetNextState("SetNextState");
                static const Name nameIsFearful("IsFearful");
                static const Name nameHandlingEnemy("HandlingEnemy");
                static const Name nameFleeing("Fleeing");
                vm::Call hate(self, nameShouldReact);
                hate.n(damageType).b(scriptedpawn::bHateInjury(self) != 0).b(scriptedpawn::bHateIndirectInjury(self) != 0);
                bool hateThisInjury = callBool(hate);
                vm::Call fear(self, nameShouldReact);
                fear.n(damageType).b(scriptedpawn::bFearInjury(self) != 0).b(scriptedpawn::bFearIndirectInjury(self) != 0);
                bool fearThisInjury = callBool(fear);
                if (hateThisInjury) {
                    vm::Call(self, nameIncreaseAgitation).obj(instigatedBy).run();
                }
                if (fearThisInjury) {
                    vm::Call(self, nameIncreaseFear).obj(instigatedBy).f(2.0f).run();
                }
                vm::Call enemy(self, nameSetEnemy);
                enemy.obj(instigatedBy);
                if (callBool(enemy)) {
                    vm::Call(self, nameSetDistressTimer).run();
                    vm::Call(self, nameSetNextState).n(nameHandlingEnemy).run();
                } else {
                    vm::Call fearful(self, nameIsFearful);
                    if (fearThisInjury && callBool(fearful)) {
                        vm::Call(self, nameSetDistressTimer).run();
                        vm::Call(self, nameSetEnemy).obj(instigatedBy).skip().b(true).run();
                        vm::Call(self, nameSetNextState).n(nameFleeing).run();
                    }
                }
            }
            if (hitPos != 0) {
                static const Name namePlayTakingHit("PlayTakingHit");
                vm::Call(self, namePlayTakingHit).byte(hitPos).run();
                scriptedpawn::TakeHitTimer(self) = 2.0f;
            }
        }

        void overrideStateFunction(UClass* cls, const char* stateName, const char* functionName, NativeFunction native)
        {
            UState* state = cls->findState(Name(stateName));
            UFunction* function = state ? state->findStateFunction(Name(functionName)) : nullptr;
            if (function) {
                function->scriptOverride = native;
            }
        }

        void runOverridden(UObject* self, UFunction* function)
        {
            NativeFunction native = function->scriptOverride;
            function->scriptOverride = nullptr;
            vm::Call(self, function).run();
            function->scriptOverride = native;
        }

        bool flagSet(UObject* flags, const char* name)
        {
            vm::Call call(flags, Name("GetBool"));
            call.n(Name(name));
            return callBool(call);
        }

        bool fordSchickRescued(UObject* flags)
        {
            return flags && flagSet(flags, "FordSchickRescued") && !flagSet(flags, "FordSchick_Dead");
        }

        UFunction* mission02PreTravel = nullptr;
        UFunction* mission04FirstFrame = nullptr;

        void nativeMission02PreTravel(UObject* self, Frame& stack, void*)
        {
            vm::finish(stack);
            runOverridden(self, mission02PreTravel);
            UObject* flags = objectField(objectField(self, "Player"), "FlagBase");
            if (fordSchickRescued(flags)) {
                constexpr uint8_t boolFlag = 0;
                vm::Call(flags, Name("SetExpiration")).n(Name("FordSchickRescued")).byte(boolFlag).i(9).run();
            }
        }

        void nativeMission04FirstFrame(UObject* self, Frame& stack, void*)
        {
            vm::finish(stack);
            runOverridden(self, mission04FirstFrame);
            if (!World::current || !fordSchickRescued(objectField(self, "flags"))) {
                return;
            }
            std::vector<UObject*> actors = World::current->actors;
            for (UObject* a : actors) {
                if (a && !a->destroyed && a->isA(Name("FordSchick"))) {
                    vm::Call(a, Name("EnterWorld")).run();
                }
            }
        }

        void overrideFunction(UFunction*& function, const char* className, const char* functionName, NativeFunction native)
        {
            if (!function) {
                UClass* cls = objects::findClass(className);
                UFunction* found = cls ? cls->findFunction(Name(functionName)) : nullptr;
                if (!found || found->outer != cls) {
                    return;
                }
                function = found;
            }
            function->scriptOverride = native;
        }

        UFunction* activeItemsConfigurationChanged = nullptr;

        void nativeActiveItemsConfigurationChanged(UObject* self, Frame& stack, void*)
        {
            vm::finish(stack);
            runOverridden(self, activeItemsConfigurationChanged);
            UObject* augs = objectField(self, "winAugsContainer");
            extension::UWindow* items = cast<extension::UWindow>(objectField(self, "winItemsContainer"));
            if (!augs || !items || *reinterpret_cast<int32_t*>(field(augs, "iconCount")) > 0) {
                return;
            }
            float column = items->width() + static_cast<float>(*reinterpret_cast<int32_t*>(field(self, "itemAugsOffsetX")));
            items->configureChild(column, items->y(), items->width(), items->height());
        }

        UFunction* hudConfigurationChanged = nullptr;

        void nativeHudConfigurationChanged(UObject* self, Frame& stack, void*)
        {
            vm::finish(stack);
            runOverridden(self, hudConfigurationChanged);
            extension::UWindow* hud = cast<extension::UWindow>(self);
            uint8_t* crossAddress = self->propertyAddress(Name("cross"));
            extension::UWindow* cross = crossAddress ? cast<extension::UWindow>(*reinterpret_cast<UObject**>(crossAddress)) : nullptr;
            if (!hud || !cross) {
                return;
            }
            float centerX = std::floor(hud->width() * 0.5f) - 1.0f;
            float centerY = std::floor(hud->height() * 0.5f) - 1.0f;
            float crossX = centerX - std::floor((cross->width() - 1.0f) * 0.5f);
            float crossY = centerY - std::floor((cross->height() - 1.0f) * 0.5f);
            cross->configureChild(crossX, crossY, cross->width(), cross->height());
        }

        void alignCrosshair()
        {
            UClass* hudClass = objects::findClass("DeusEx.DeusExHUD");
            UFunction* function = hudClass ? hudClass->findFunction(Name("ConfigurationChanged")) : nullptr;
            if (!function || function->outer != hudClass) {
                return;
            }
            hudConfigurationChanged = function;
            function->scriptOverride = nativeHudConfigurationChanged;
        }

        UFunction* scopeDrawWindow = nullptr;

        void nativeScopeDrawWindow(UObject* self, Frame& stack, void*)
        {
            UObject* gcObject = vm::get<UObject*>(stack);
            vm::finish(stack);
            extension::UWindow* view = cast<extension::UWindow>(self);
            extension::UGC* gc = cast<extension::UGC>(gcObject);
            if (!view || !gc) {
                return;
            }
            float width = view->width();
            float height = view->height();
            float scale = std::max(std::min(width / 640.0f, height / 480.0f), 1.0f);
            float bleedLeft = gc->bleedLeft;
            float bleedRight = gc->bleedRight;
            float bleedEdge = gc->bleedEdge;
            view->width() = width / scale;
            view->height() = height / scale;
            gc->drawScale = scale;
            gc->bleedLeft = bleedLeft / scale;
            gc->bleedRight = bleedRight / scale;
            gc->bleedEdge = std::floor(bleedEdge / scale);
            NativeFunction native = scopeDrawWindow->scriptOverride;
            scopeDrawWindow->scriptOverride = nullptr;
            vm::Call call(self, scopeDrawWindow->name);
            call.obj(gcObject);
            call.run();
            scopeDrawWindow->scriptOverride = native;
            gc->drawScale = 1;
            gc->bleedLeft = bleedLeft;
            gc->bleedRight = bleedRight;
            gc->bleedEdge = bleedEdge;
            view->width() = width;
            view->height() = height;
        }

        void scaleScopeView()
        {
            UClass* scopeClass = objects::findClass("DeusEx.DeusExScopeView");
            UFunction* function = scopeClass ? scopeClass->findFunction(Name("DrawWindow")) : nullptr;
            if (!function || function->outer != scopeClass) {
                return;
            }
            scopeDrawWindow = function;
            function->scriptOverride = nativeScopeDrawWindow;
        }

        void resumeIncapacitatedAnim(UObject* pawn)
        {
            if (!vanillaFixes || !pawn->stateFrame || pawn->stateFrame->latentAction != latent::Sleep || !actor::bAnimFinished(pawn) || actor::bAnimLoop(pawn)) {
                return;
            }
            static const Name nameStunned("Stunned");
            static const Name nameRubbingEyes("RubbingEyes");
            static const Name namePlayStunned("PlayStunned");
            static const Name namePlayRubbingEyes("PlayRubbingEyes");
            Name state = vm::stateName(pawn);
            if (state == nameStunned) {
                vm::Call(pawn, namePlayStunned).run();
            } else if (state == nameRubbingEyes) {
                vm::Call(pawn, namePlayRubbingEyes).run();
            }
        }
    }

    namespace deusex {
        bool renderIterate(World& world, UObject* owner, const std::function<void(UObject* item)>& emit)
        {
            UObject* cls = actor::RenderIteratorClass(owner);
            UObject*& iterator = actor::RenderInterface(owner);
            if (iterator && iterator->destroyed) {
                iterator = nullptr;
            }
            if (cls && !iterator) {
                iterator = objects::newObject(cast<UClass>(cls), owner, Name(), RF_Transient);
            } else if (!cls && iterator) {
                objects::destroyObject(iterator);
                iterator = nullptr;
            }
            if (!iterator) {
                return false;
            }
            UObject* player = world.player();
            static const Name nameInit("Init");
            vm::Call init(iterator, nameInit);
            if (init.valid()) {
                init.obj(player).run();
            }
            *reinterpret_cast<UObject**>(field(iterator, "Observer")) = player;
            static const Name nameParticleIterator("ParticleIterator");
            static const Name nameLaserIterator("LaserIterator");
            int32_t& index = *reinterpret_cast<int32_t*>(field(iterator, "Index"));
            int32_t& maxItems = *reinterpret_cast<int32_t*>(field(iterator, "MaxItems"));
            for (index = 0; index < maxItems; index++) {
                UObject* item = iterator->outer;
                if (iterator->isA(nameParticleIterator)) {
                    item = particleCurrentItem(world, iterator, index);
                } else if (iterator->isA(nameLaserIterator)) {
                    item = laserCurrentItem(world, iterator, index, maxItems);
                }
                emit(item);
            }
            return true;
        }

        bool scriptedPawnTick(World& world, UObject* pawn, float deltaSeconds)
        {
            float lastRendered = std::max(world.timeSeconds - actor::LastRenderTime(pawn), 0.0f);
            if (scriptedpawn::bDisappear(pawn) && lastRendered > 5.0f) {
                world.destroy(pawn);
                return false;
            }
            float& prePivotTime = scriptedpawn::PrePivotTime(pawn);
            if (prePivotTime > 0 && deltaSeconds < prePivotTime) {
                actor::PrePivot(pawn) = actor::PrePivot(pawn) + (scriptedpawn::DesiredPrePivot(pawn) - actor::PrePivot(pawn)) * deltaSeconds / prePivotTime;
                prePivotTime -= deltaSeconds;
            } else {
                actor::PrePivot(pawn) = scriptedpawn::DesiredPrePivot(pawn);
                prePivotTime = 0;
            }
            resumeIncapacitatedAnim(pawn);
            bool lowPriority = !(scriptedpawn::bTickVisibleOnly(pawn) && actor::DistanceFromPlayer(pawn) > 1200.0f);

            auto decrement = [deltaSeconds](float& timer) {
                timer = std::max(timer - deltaSeconds, 0.0f);
            };
            auto sustainDecay = [deltaSeconds](float& timer, float rate) {
                float decay = 0;
                if (timer > 0) {
                    if (timer < deltaSeconds) {
                        decay = (1.0f - timer / deltaSeconds) * deltaSeconds * rate;
                        timer = 0;
                    } else {
                        timer -= deltaSeconds;
                    }
                } else {
                    decay = deltaSeconds * rate;
                }
                return decay;
            };

            decrement(scriptedpawn::AgitationCheckTimer(pawn));
            float agitationDecay = sustainDecay(scriptedpawn::AgitationTimer(pawn), scriptedpawn::AgitationDecayRate(pawn));
            if (scriptedpawn::bAlliancesChanged(pawn) && agitationDecay > 0) {
                scriptedpawn::bAlliancesChanged(pawn) = 0;
                static const Name nameAlliancesEx("AlliancesEx");
                UProperty* property = pawn->cls->findProperty(nameAlliancesEx);
                if (property && property->structType) {
                    static const Name nameAllianceName("AllianceName");
                    static const Name nameAgitationLevel("AgitationLevel");
                    static const Name namePermanent("bPermanent");
                    UProperty* nameProperty = property->structType->findProperty(nameAllianceName);
                    UProperty* agitationProperty = property->structType->findProperty(nameAgitationLevel);
                    UProperty* permanentProperty = property->structType->findProperty(namePermanent);
                    for (int32_t i = 0; i < property->arrayDim; i++) {
                        uint8_t* entry = pawn->data + property->offset + static_cast<size_t>(i) * property->elementSize();
                        float& agitation = *reinterpret_cast<float*>(entry + agitationProperty->offset);
                        bool permanent = *reinterpret_cast<uint32_t*>(entry + permanentProperty->offset) != 0;
                        if (*reinterpret_cast<Name*>(entry + nameProperty->offset) != Name() && !permanent && agitation > 0) {
                            scriptedpawn::bAlliancesChanged(pawn) = 1;
                            agitation = std::max(agitation - agitationDecay, 0.0f);
                        }
                    }
                }
            }
            float fearDecay = sustainDecay(scriptedpawn::FearTimer(pawn), scriptedpawn::FearDecayRate(pawn));
            scriptedpawn::FearLevel(pawn) = std::max(scriptedpawn::FearLevel(pawn) - fearDecay, 0.0f);

            decrement(scriptedpawn::AlarmTimer(pawn));
            if (pawn::Weapon(pawn)) {
                scriptedpawn::WeaponTimer(pawn) += deltaSeconds;
            } else {
                scriptedpawn::WeaponTimer(pawn) = 0;
            }
            decrement(scriptedpawn::FireTimer(pawn));
            decrement(scriptedpawn::SpecialTimer(pawn));
            if (pawn::Weapon(pawn)) {
                scriptedpawn::ReloadTimer(pawn) -= deltaSeconds;
            } else {
                scriptedpawn::ReloadTimer(pawn) = 0;
            }
            decrement(scriptedpawn::AvoidWallTimer(pawn));
            decrement(scriptedpawn::AvoidBumpTimer(pawn));
            decrement(scriptedpawn::ObstacleTimer(pawn));
            decrement(scriptedpawn::CloakEMPTimer(pawn));
            decrement(scriptedpawn::TakeHitTimer(pawn));
            decrement(scriptedpawn::CarcassCheckTimer(pawn));
            float& potentialEnemyTimer = scriptedpawn::PotentialEnemyTimer(pawn);
            potentialEnemyTimer -= deltaSeconds;
            if (potentialEnemyTimer <= 0) {
                potentialEnemyTimer = 0;
                scriptedpawn::PotentialEnemyAlliance(pawn) = Name();
            }
            decrement(scriptedpawn::BeamCheckTimer(pawn));
            decrement(scriptedpawn::FutzTimer(pawn));
            decrement(scriptedpawn::PlayerAgitationTimer(pawn));
            float& distressTimer = scriptedpawn::DistressTimer(pawn);
            if (distressTimer >= 0) {
                distressTimer += deltaSeconds;
                if (distressTimer > scriptedpawn::FearSustainTime(pawn)) {
                    distressTimer = -1;
                }
            }

            if (scriptedpawn::bHasCloak(pawn)) {
                static const Name nameEnableCloak("EnableCloak");
                vm::Call call(pawn, nameEnableCloak);
                if (call.valid()) {
                    call.b(pawn::Health(pawn) <= scriptedpawn::CloakThreshold(pawn)).run();
                }
            }
            if (pawn::bAdvancedTactics(pawn) && (actor::Acceleration(pawn).zero() || actor::Physics(pawn) != PHYS_Walking || scriptedpawn::TurnDirection(pawn) == 0)) {
                pawn::bAdvancedTactics(pawn) = 0;
                if (scriptedpawn::TurnDirection(pawn) != 0) {
                    pawn::MoveTimer(pawn) -= 4.0f;
                }
                scriptedpawn::ActorAvoiding(pawn) = nullptr;
                scriptedpawn::NextDirection(pawn) = 0;
                scriptedpawn::TurnDirection(pawn) = 0;
                scriptedpawn::bClearedObstacle(pawn) = 1;
                scriptedpawn::ObstacleTimer(pawn) = 0;
            }
            if (pawn::bOnFire(pawn)) {
                pawn::burnTimer(pawn) += deltaSeconds;
                if (pawn::burnTimer(pawn) >= scriptedpawn::BurnPeriod(pawn)) {
                    static const Name nameExtinguishFire("ExtinguishFire");
                    vm::Call(pawn, nameExtinguishFire).run();
                }
            }
            if (pawn->destroyed) {
                return false;
            }
            if (lowPriority && scriptedpawn::BleedRate(pawn) > 0 && scriptedpawn::bCanBleed(pawn)) {
                float speed = std::clamp(actor::Velocity(pawn).size() / 512.0f, 0.05f, 1.0f);
                float period = ((1.0f - std::clamp(scriptedpawn::BleedRate(pawn), 0.0f, 1.0f)) + 0.1f) / speed;
                float& dropCounter = scriptedpawn::DropCounter(pawn);
                dropCounter += deltaSeconds;
                static const Name nameSpurtBlood("SpurtBlood");
                while (dropCounter >= period && !pawn->destroyed) {
                    vm::Call(pawn, nameSpurtBlood).run();
                    dropCounter -= period;
                }
                scriptedpawn::BleedRate(pawn) -= deltaSeconds / scriptedpawn::ClotPeriod(pawn);
                if (scriptedpawn::BleedRate(pawn) <= 0) {
                    dropCounter = 0;
                    scriptedpawn::BleedRate(pawn) = 0;
                }
            }
            return !pawn->destroyed;
        }

        void applyVanillaFixes()
        {
            std::string section = config::system().get("Engine.Engine", "GameEngine").value_or("DeusEx.DeusExGameEngine");
            vanillaFixes = !iequals(config::system().get(section, "FixVanillaBugs").value_or("True"), "False");
            UClass* scripted = engineClasses().scriptedPawn;
            if (!scripted) {
                return;
            }
            for (const char* stateName : { "Stunned", "RubbingEyes" }) {
                overrideStateFunction(scripted, stateName, "TakeDamage", vanillaFixes ? nativeIncapacitatedTakeDamage : nullptr);
                overrideStateFunction(scripted, stateName, "ReactToInjury", vanillaFixes ? nativeIncapacitatedReactToInjury : nullptr);
            }
            overrideFunction(mission02PreTravel, "DeusEx.Mission02", "PreTravel", vanillaFixes ? nativeMission02PreTravel : nullptr);
            overrideFunction(mission04FirstFrame, "DeusEx.Mission04", "FirstFrame", vanillaFixes ? nativeMission04FirstFrame : nullptr);
            overrideFunction(activeItemsConfigurationChanged, "DeusEx.HUDActiveItemsDisplay", "ConfigurationChanged", vanillaFixes ? nativeActiveItemsConfigurationChanged : nullptr);
        }

        void shatterMirrorsIntoGlass(World& world)
        {
            constexpr uint32_t PF_Mirrored = 0x08000000;
            UClass* moverClass = objects::findClass("DeusEx.DeusExMover");
            UClass* woodClass = objects::findClass("DeusEx.WoodFragment");
            UClass* glassClass = objects::findClass("DeusEx.GlassFragment");
            if (!moverClass || !woodClass || !glassClass) {
                return;
            }
            for (UObject* a : world.actors) {
                if (!a || a->destroyed || !a->isA(moverClass) || !deusexmover::bBreakable(a) || deusexmover::FragmentClass(a) != woodClass) {
                    continue;
                }
                UModel* brush = cast<UModel>(actor::Brush(a));
                if (!brush) {
                    continue;
                }
                objects::ensureLoaded(brush);
                if (!brush->polys) {
                    continue;
                }
                objects::ensureLoaded(brush->polys);
                bool mirrored = std::any_of(brush->polys->polys.begin(), brush->polys->polys.end(), [](const Poly& poly) {
                    return (poly.polyFlags & PF_Mirrored) != 0;
                });
                if (!mirrored) {
                    continue;
                }
                deusexmover::FragmentClass(a) = glassClass;
                deusexmover::ExplodeSound1(a) = objects::loadObject("DeusExSounds.Generic.GlassBreakLarge", nullptr);
                deusexmover::ExplodeSound2(a) = objects::loadObject("DeusExSounds.Generic.GlassBreakSmall", nullptr);
            }
        }

        void levelLoaded(World& world)
        {
            applyVanillaFixes();
            shatterMirrorsIntoGlass(world);
            alignCrosshair();
            scaleScopeView();
            resetBots(world);
            applyMatchSpeed(world);
            DeusExState& s = state();
            s.levelInfo = nullptr;
            s.mission = nullptr;
            UClass* levelInfoClass = objects::findClass("DeusEx.DeusExLevelInfo");
            for (UObject* a : world.actors) {
                if (a && levelInfoClass && a->isA(levelInfoClass)) {
                    s.levelInfo = a;
                    break;
                }
            }
            std::string conversations = s.levelInfo ? deusexlevelinfo::ConversationPackage(s.levelInfo) : std::string();
            std::string textPackage = conversations.empty() || iequals(conversations, "DeusExConversations") ? "DeusExConText" : conversations + "Text";
            if (!s.missionList || !iequals(s.missionList->outermost()->name.str(), textPackage)) {
                objects::loadPackage(Name(textPackage));
                s.missionList = objects::findObject(textPackage + ".ConMissionList", nullptr);
                objects::flushLoads();
            }
            if (!s.missionList || !s.levelInfo) {
                return;
            }
            int32_t missionNumber = deusexlevelinfo::missionNumber(s.levelInfo);
            for (UObject* item = objectField(s.missionList, "missions"); item; item = objectField(item, "Next")) {
                UObject* mission = objectField(item, "ConObject");
                if (!mission) {
                    continue;
                }
                objects::ensureLoaded(mission);
                uint8_t* number = field(mission, "missionNumber");
                if (number && *reinterpret_cast<int32_t*>(number) == missionNumber) {
                    s.mission = mission;
                    break;
                }
            }
            objects::flushLoads();
            linkConversations();
        }
    }

    namespace engine {
        void registerDeusExNatives()
        {
            vm::registerNative(2100, nativeConBindEvents);
            vm::registerNative(2101, nativeConBindEvents);
            vm::registerNative(2102, nativeConBindEvents);
            vm::registerNative(2106, nativeGetAllianceType);
            vm::registerNative(2107, nativeGetPawnAllianceType);
            vm::registerNative(2105, nativeIsValidEnemy);
            vm::registerNative(2109, nativeAddCarcass);
            vm::registerNative(2108, nativeHaveSeenCarcass);
            vm::registerNative(3015, nativeCreateDumpLocation);
            vm::registerNative(3014, nativeCreateDataVaultImageNote);
            vm::registerNative(3013, nativeCreateGameDirectory);
            vm::registerNative(3010, nativeCreateLog);
            vm::registerNative(3003, nativeCreateHistoryEvent);
            vm::registerNative(3002, nativeCreateHistory);
            vm::registerNative(3001, nativeSetBoolFlagFromString);
            vm::registerNative(1099, nativeGetDeusExVersion);
            vm::registerNative(3011, nativeSaveGame);
            vm::registerNative(3012, nativeDeleteSaveGameFiles);
            vm::registerNative(3016, nativeUnloadTexture);
            vm::registerNative(3075, nativeUpdateTimeStamp);
            vm::registerNative(3017, nativeUpdateParticles);
            for (int32_t index = 3020; index <= 3040; index++) {
                vm::registerNative(index, nativeNothing);
            }
            vm::registerNative(3020, nativeEmptyString);
            vm::registerNative(3021, nativeEmptyString);
            vm::registerNative(3022, nativeZeroInt);
            vm::registerNative(3023, nativeZeroInt);
            vm::registerNative(3024, nativeFalse);
            vm::registerNative(3027, nativeFalse);
            vm::registerNative(3028, nativeFalse);
            vm::registerNative(3029, nativeZeroInt);
            vm::registerNative(3030, nativeFalse);
            vm::registerNative(3034, nativeZeroInt);
            vm::registerNative(3035, nativeEmptyString);
            vm::registerNative(3039, nativeFalse);
            vm::registerNative(3040, nativeZeroInt);
            vm::registerNative(3080, nativeGetGameDirectory);
            vm::registerNative(3081, nativeGetNewSaveFileIndex);
            vm::registerNative(3082, nativeGenerateSaveFilename);
            vm::registerNative(3083, nativeGenerateNewSaveFilename);
            vm::registerNative(3084, nativeGetDirCount);
            vm::registerNative(3085, nativeGetDirFilename);
            vm::registerNative(3086, nativeSetDirType);
            vm::registerNative(3087, nativeSetDirFilter);
            vm::registerNative(3088, nativeGetSaveInfo);
            vm::registerNative(3089, nativeGetSaveInfoFromDirectoryIndex);
            vm::registerNative(3090, nativeGetTempSaveInfo);
            vm::registerNative(3091, nativeNothing);
            vm::registerNative(3092, nativeNothing);
            vm::registerNative(3093, nativeGetSaveFreeSpace);
            vm::registerNative(3094, nativeGetSaveDirectorySize);
        }
    }
}
