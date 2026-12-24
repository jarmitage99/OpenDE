#include "core/config.h"
#include "core/objects.h"
#include "core/vm.h"
#include "deusex/deusex.h"
#include "engine/actor.h"
#include "engine/console.h"
#include "engine/input.h"
#include "engine/props_engine.h"
#include "engine/props_extension.h"
#include "engine/world.h"
#include "extension/extension.h"
#include "extension/windows.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <memory>
#include <string>
#include <utility>

namespace {
    std::unique_ptr<dx::World> freshWorld(const std::string& map)
    {
        dx::engine::initialize(DEUSEX_GAME_DATA);
        dx::config::system().set("Engine.Engine", "Root", "DeusEx.DeusExRootWindow");
        dx::objects::unloadPackage(dx::Name(map));
        auto world = std::make_unique<dx::World>();
        world->inputHook = [](dx::UObject* player, float delta) {
            dx::console::readInput(player, delta);
        };
        REQUIRE(world->loadMap(map));
        return world;
    }

    void releaseWorld(std::unique_ptr<dx::World>& world, const std::string& map)
    {
        dx::console::resetInput(world->player());
        dx::objects::unloadPackage(dx::Name(map));
        world.reset();
    }

    dx::UObject* findActor(dx::World& world, const char* name)
    {
        for (dx::UObject* a : world.actors) {
            if (a && !a->destroyed && a->name == dx::Name(name)) {
                return a;
            }
        }
        return nullptr;
    }

    void tick(dx::World& world, int frames)
    {
        for (int i = 0; i < frames; i++) {
            world.tick(1.0f / 30.0f);
        }
    }

    dx::UObject* objectProperty(dx::UObject* object, const char* name)
    {
        dx::UProperty* property = object->cls->findProperty(dx::Name(name));
        REQUIRE(property != nullptr);
        return *reinterpret_cast<dx::UObject**>(object->data + property->offset);
    }

    bool startInfoLink(dx::UObject* player, const char* name)
    {
        dx::vm::Call call(player, dx::Name("StartDataLinkTransmission"));
        call.s(name);
        call.skip();
        call.run();
        return *reinterpret_cast<uint32_t*>(call.returnValue()) != 0;
    }

    class BlankCanvas : public dx::Canvas2D {
    public:
        float width() const override
        {
            return 1280;
        }

        float height() const override
        {
            return 720;
        }

        void setClip(float, float, float, float) override
        {
        }

        void clearClip() override
        {
        }

        void drawTile(dx::UTexture*, float, float, float, float, float, float, float, float, dx::LinearColor, dx::BlendStyle, bool) override
        {
        }

        void drawRect(float, float, float, float, dx::LinearColor, dx::BlendStyle) override
        {
        }

        void drawLine(float, float, float, float, dx::LinearColor) override
        {
        }
    };

    std::vector<dx::UObject*> skinsOf(dx::UObject* actor)
    {
        std::vector<dx::UObject*> skins;
        for (int i = 0; i < 8; i++) {
            skins.push_back(dx::actor::MultiSkins(actor, i));
        }
        skins.push_back(dx::actor::Skin(actor));
        return skins;
    }

    dx::UObject* flagBase(dx::World& world)
    {
        return objectProperty(world.player(), "FlagBase");
    }

    bool flagSet(dx::World& world, const char* name)
    {
        dx::vm::Call call(flagBase(world), dx::Name("GetBool"));
        call.n(dx::Name(name)).run();
        return *reinterpret_cast<uint32_t*>(call.returnValue()) != 0;
    }

    void setFlag(dx::World& world, const char* name)
    {
        dx::vm::Call(flagBase(world), dx::Name("SetBool")).n(dx::Name(name)).b(true).b(true).i(0).run();
        REQUIRE(flagSet(world, name));
    }

    void setVanillaFixes(bool enabled)
    {
        std::string section = dx::config::system().get("Engine.Engine", "GameEngine").value_or("DeusEx.DeusExGameEngine");
        dx::config::system().set(section, "FixVanillaBugs", enabled ? "True" : "False");
        dx::deusex::applyVanillaFixes();
    }

    bool rescueLastsUntilMission(int32_t mission, bool killed)
    {
        std::unique_ptr<dx::World> world = freshWorld("02_NYC_Underground");
        tick(*world, 60);
        dx::UObject* ford = findActor(*world, "FordSchick0");
        dx::UObject* exit = findActor(*world, "FlagTrigger0");
        REQUIRE(ford != nullptr);
        REQUIRE(exit != nullptr);
        REQUIRE_FALSE(flagSet(*world, "FordSchickRescued"));
        dx::vm::Call(ford, dx::Name("SetLocation")).v(dx::actor::Location(exit)).run();
        REQUIRE(flagSet(*world, "FordSchickRescued"));
        if (killed) {
            setFlag(*world, "FordSchick_Dead");
        }
        dx::UObject* script = nullptr;
        for (dx::UObject* a : world->actors) {
            if (a && !a->destroyed && a->isA(dx::Name("Mission02"))) {
                script = a;
            }
        }
        REQUIRE(script != nullptr);
        dx::vm::Call(script, dx::Name("PreTravel")).run();
        dx::vm::Call(flagBase(*world), dx::Name("DeleteExpiredFlags")).i(mission).run();
        bool lasts = flagSet(*world, "FordSchickRescued");
        releaseWorld(world, "02_NYC_Underground");
        return lasts;
    }

    std::unique_ptr<dx::World> arriveInMap(const std::string& map, bool rescued)
    {
        std::unique_ptr<dx::World> world = freshWorld(map);
        setFlag(*world, "PlayerTraveling");
        if (rescued) {
            setFlag(*world, "FordSchickRescued");
        }
        tick(*world, 90);
        REQUIRE_FALSE(flagSet(*world, "PlayerTraveling"));
        return world;
    }

    bool fordMeetsPlayer(const std::string& map, bool rescued)
    {
        std::unique_ptr<dx::World> world = arriveInMap(map, rescued);
        dx::UObject* player = world->player();
        dx::UObject* ford = findActor(*world, "FordSchick0");
        REQUIRE(ford != nullptr);
        dx::Vector spot = *reinterpret_cast<dx::Vector*>(ford->propertyAddress(dx::Name("WorldPosition")));
        bool visible = !dx::actor::bHidden(ford);
        REQUIRE(world->farMoveActor(player, spot + dx::Vector { 60, 40, 0 }, false, false));
        tick(*world, 30);
        constexpr uint8_t frobInvoke = 1;
        dx::vm::Call talk(player, dx::Name("StartConversation"));
        talk.obj(ford).byte(frobInvoke).run();
        bool talks = *reinterpret_cast<uint32_t*>(talk.returnValue()) != 0;
        CHECK(visible == talks);
        releaseWorld(world, map);
        return visible;
    }

    void playConversation(dx::World& world, const char* npcClass, const char* conversation)
    {
        dx::UObject* player = world.player();
        dx::UObject* npc = nullptr;
        for (dx::UObject* a : world.actors) {
            if (a && !a->destroyed && a->isA(dx::Name(npcClass))) {
                npc = a;
            }
        }
        REQUIRE(npc != nullptr);
        REQUIRE(world.farMoveActor(player, dx::actor::Location(npc) + dx::Vector { 60, 40, 0 }, false, false));
        dx::vm::Call talk(player, dx::Name("StartConversationByName"));
        talk.n(dx::Name(conversation)).obj(npc).b(false).b(false).run();
        REQUIRE(*reinterpret_cast<uint32_t*>(talk.returnValue()) != 0);
        for (int i = 0; i < 1800; i++) {
            dx::UObject* play = objectProperty(player, "conPlay");
            dx::UObject* event = play ? objectProperty(play, "currentEvent") : nullptr;
            if (!play || (event && event->isA(dx::Name("ConEventChoice")))) {
                break;
            }
            if (event && event->isA(dx::Name("ConEventSpeech"))) {
                dx::vm::Call(play, dx::Name("PlayNextEvent")).run();
            }
            tick(world, 1);
            dx::extension::tick(1.0f / 30.0f);
        }
    }

    bool fordGivesUpgrade()
    {
        std::unique_ptr<dx::World> world = arriveInMap("08_NYC_Smug", true);
        dx::UObject* player = world->player();
        dx::UClass* upgrade = dx::objects::findClass("DeusEx.AugmentationUpgradeCannister");
        REQUIRE(upgrade != nullptr);
        auto carriesUpgrade = [&]() {
            dx::vm::Call find(player, dx::Name("FindInventoryType"));
            find.obj(upgrade).run();
            return *reinterpret_cast<dx::UObject**>(find.returnValue()) != nullptr;
        };
        REQUIRE_FALSE(carriesUpgrade());
        playConversation(*world, "FordSchick", "M08MeetFordSchick");
        REQUIRE(objectProperty(player, "conPlay") == nullptr);
        bool given = carriesUpgrade();
        releaseWorld(world, "08_NYC_Smug");
        return given;
    }

    std::vector<std::string> smugglerOffers(bool rescued)
    {
        std::unique_ptr<dx::World> world = arriveInMap("04_NYC_Smug", rescued);
        dx::UObject* player = world->player();
        *reinterpret_cast<int32_t*>(player->propertyAddress(dx::Name("Credits"))) = 10000;
        playConversation(*world, "Smuggler", "M04MeetSmuggler");
        dx::UObject* play = objectProperty(player, "conPlay");
        REQUIRE(play != nullptr);
        tick(*world, 5);
        dx::UObject* window = objectProperty(play, "conWinThird");
        REQUIRE(window != nullptr);
        int32_t count = *reinterpret_cast<int32_t*>(window->propertyAddress(dx::Name("numChoices")));
        std::vector<std::string> offers;
        for (int i = 0; i < count; i++) {
            dx::UObject* button = *reinterpret_cast<dx::UObject**>(window->propertyAddress(dx::Name("conChoices"), i));
            dx::vm::Call choice(button, dx::Name("GetUserObject"));
            choice.run();
            dx::UObject* offer = *reinterpret_cast<dx::UObject**>(choice.returnValue());
            offers.push_back(*reinterpret_cast<std::string*>(offer->propertyAddress(dx::Name("choiceText"))));
        }
        dx::vm::Call(play, dx::Name("TerminateConversation")).run();
        for (int i = 0; i < 300 && objectProperty(player, "conPlay"); i++) {
            tick(*world, 1);
            dx::extension::tick(1.0f / 30.0f);
        }
        REQUIRE(objectProperty(player, "conPlay") == nullptr);
        releaseWorld(world, "04_NYC_Smug");
        return offers;
    }
}

TEST_CASE("player climbs a ladder by walking into it while looking up", "[data]")
{
    std::unique_ptr<dx::World> world = freshWorld("01_NYC_UNATCOIsland");
    dx::UObject* player = world->player();
    REQUIRE(player != nullptr);
    dx::console::execute(player, "teleport 6040 -1742 260 16384");
    tick(*world, 10);
    float startZ = dx::actor::Location(player).z;
    CHECK(startZ < 270.0f);
    dx::pawn::ViewRotation(player).pitch = 8000;
    uint8_t forward = dx::console::keyFromName("W");
    dx::console::key(forward, dx::IST_Press, 0);
    tick(*world, 30);
    dx::console::key(forward, dx::IST_Release, 0);
    float climbed = dx::actor::Location(player).z - startZ;
    CHECK(climbed > 60.0f);
    CHECK(dx::actor::Physics(player) == 1);
    tick(*world, 30);
    CHECK(dx::actor::Location(player).z - startZ > 60.0f);
    releaseWorld(world, "01_NYC_UNATCOIsland");
}

TEST_CASE("ladder climbing speed follows the view pitch", "[data]")
{
    std::unique_ptr<dx::World> world = freshWorld("01_NYC_UNATCOIsland");
    dx::UObject* player = world->player();
    REQUIRE(player != nullptr);
    uint8_t forward = dx::console::keyFromName("W");
    auto climb = [&](int32_t pitch) {
        dx::console::execute(player, "teleport 6040 -1742 260 16384");
        tick(*world, 10);
        float startZ = dx::actor::Location(player).z;
        dx::pawn::ViewRotation(player).pitch = pitch;
        dx::console::key(forward, dx::IST_Press, 0);
        tick(*world, 10);
        float steadyZ = dx::actor::Location(player).z;
        tick(*world, 15);
        dx::console::key(forward, dx::IST_Release, 0);
        float speed = (dx::actor::Location(player).z - steadyZ) / 0.5f;
        float climbed = dx::actor::Location(player).z - startZ;
        tick(*world, 10);
        return std::make_pair(climbed, speed);
    };
    auto [level, levelSpeed] = climb(0);
    auto [slight, slightSpeed] = climb(3000);
    auto [straightUp, straightUpSpeed] = climb(16384);
    CHECK(level > 1.0f);
    CHECK(slight > 10.0f);
    CHECK(slightSpeed == Catch::Approx(46.0f).margin(4.0f));
    CHECK(straightUpSpeed == Catch::Approx(161.0f).margin(8.0f));
    CHECK(dx::actor::Physics(player) == 1);
    releaseWorld(world, "01_NYC_UNATCOIsland");
}

TEST_CASE("traces do not report actors behind level geometry", "[data]")
{
    std::unique_ptr<dx::World> world = freshWorld("04_NYC_NSFHQ");
    dx::UObject* barrel = findActor(*world, "Barrel64");
    REQUIRE(barrel != nullptr);
    dx::Vector start { 61.99f, 1328.6f, -240.0f };
    dx::Vector end { 61.99f, 6328.6f, -240.0f };
    std::vector<dx::CheckResult> hits = world->multiLineCheck(start, end, {}, nullptr, dx::TRACE_AllColliding);
    REQUIRE_FALSE(hits.empty());
    CHECK(hits.front().actor == world->levelInfo);
    bool barrelHit = false;
    for (const dx::CheckResult& hit : hits) {
        if (hit.actor == barrel) {
            barrelHit = true;
        }
    }
    CHECK_FALSE(barrelHit);
    std::vector<dx::CheckResult> actorsOnly = world->multiLineCheck(start, end, {}, nullptr, dx::TRACE_AllColliding & ~(dx::TRACE_Level | dx::TRACE_LevelGeometry));
    bool barrelWithoutLevel = false;
    for (const dx::CheckResult& hit : actorsOnly) {
        if (hit.actor == barrel) {
            barrelWithoutLevel = true;
        }
    }
    CHECK(barrelWithoutLevel);
    releaseWorld(world, "04_NYC_NSFHQ");
}

TEST_CASE("level traces report the texture of the surface that was hit", "[data]")
{
    std::unique_ptr<dx::World> world = freshWorld("01_NYC_UNATCOIsland");
    dx::CheckResult hit;
    REQUIRE(world->lineCheck(hit, { 6040, -1742, 300 }, { 6040, -1600, 300 }, {}, nullptr, dx::TRACE_World));
    REQUIRE(hit.material != nullptr);
    CHECK(hit.material->name == dx::Name("LadrBrwnMetal"));
    REQUIRE(hit.material->outer != nullptr);
    CHECK(hit.material->outer->name == dx::Name("Ladder"));
    releaseWorld(world, "01_NYC_UNATCOIsland");
}

TEST_CASE("player swims in a water zone", "[data]")
{
    std::unique_ptr<dx::World> world = freshWorld("01_NYC_UNATCOIsland");
    dx::UObject* player = world->player();
    REQUIRE(player != nullptr);
    dx::console::execute(player, "teleport -2802 6641 -480 0");
    tick(*world, 20);
    REQUIRE(dx::region(player).zone != nullptr);
    CHECK(dx::region(player).zone->name == dx::Name("WaterZone1"));
    CHECK(dx::actor::Physics(player) == 3);
    releaseWorld(world, "01_NYC_UNATCOIsland");
}

TEST_CASE("frobbing an unlocked door opens it", "[data]")
{
    std::unique_ptr<dx::World> world = freshWorld("01_NYC_UNATCOIsland");
    dx::UObject* player = world->player();
    dx::UObject* door = findActor(*world, "DeusExMover9");
    REQUIRE(door != nullptr);
    dx::Vector closed = dx::actor::Location(door);
    dx::Rotator closedRotation = dx::actor::Rotation(door);
    dx::vm::Call frob(door, dx::Name("Frob"));
    REQUIRE(frob.valid());
    frob.obj(player).obj(nullptr).run();
    tick(*world, 90);
    dx::Vector moved = dx::actor::Location(door) - closed;
    dx::Rotator turned = dx::actor::Rotation(door);
    bool changed = moved.sizeSquared() > 1.0f || turned.yaw != closedRotation.yaw || turned.pitch != closedRotation.pitch;
    CHECK(changed);
    CHECK(dx::mover::KeyNum(door) == 1);
    releaseWorld(world, "01_NYC_UNATCOIsland");
}

TEST_CASE("each mission starts its mission script with a living player", "[data]")
{
    const std::pair<const char*, const char*> missions[] = {
        { "00_Training", "Mission00" },
        { "01_NYC_UNATCOIsland", "Mission01" },
        { "02_NYC_BatteryPark", "Mission02" },
        { "03_NYC_UNATCOIsland", "Mission03" },
        { "04_NYC_UNATCOIsland", "Mission04" },
        { "05_NYC_UNATCOMJ12lab", "Mission05" },
        { "06_HongKong_Helibase", "Mission06" },
        { "08_NYC_Street", "Mission08" },
        { "09_NYC_Dockyard", "Mission09" },
        { "10_Paris_Catacombs", "Mission10" },
        { "11_Paris_Cathedral", "Mission11" },
        { "12_Vandenberg_Cmd", "Mission12" },
        { "14_Vandenberg_Sub", "Mission14" },
        { "15_Area51_Bunker", "Mission15" },
        { "99_Endgame1", "MissionEndgame" },
    };
    for (const auto& [map, script] : missions) {
        INFO(map);
        std::unique_ptr<dx::World> world = freshWorld(map);
        tick(*world, 60);
        dx::UObject* mission = nullptr;
        for (dx::UObject* a : world->actors) {
            if (a && !a->destroyed && a->isA(dx::Name("MissionScript"))) {
                mission = a;
            }
        }
        REQUIRE(mission != nullptr);
        CHECK(mission->cls->name == dx::Name(script));
        REQUIRE(world->player() != nullptr);
        CHECK(dx::pawn::Health(world->player()) > 0);
        releaseWorld(world, map);
    }
}

TEST_CASE("animals looking for food do not stall the ocean lab", "[data]")
{
    std::unique_ptr<dx::World> world = freshWorld("14_OceanLab_Lab");
    auto start = std::chrono::steady_clock::now();
    tick(*world, 300);
    double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    CHECK(seconds < 60.0);
    releaseWorld(world, "14_OceanLab_Lab");
}

TEST_CASE("picking a weak lock with one lockpick unlocks the door and uses the pick", "[data]")
{
    std::unique_ptr<dx::World> world = freshWorld("01_NYC_UNATCOIsland");
    dx::UObject* player = world->player();
    dx::UObject* door = findActor(*world, "DeusExMover10");
    REQUIRE(door != nullptr);
    dx::UProperty* locked = door->cls->findProperty(dx::Name("bLocked"));
    REQUIRE(locked != nullptr);
    REQUIRE(locked->toText(door->data + locked->offset) == "True");
    dx::console::execute(player, "teleport 1872 -1808 -100 16384");
    dx::console::execute(player, "lookat 1872 -1748 -80");
    dx::console::execute(player, "giveitem DeusEx.Lockpick");
    dx::UObject* pick = nullptr;
    for (dx::UObject* item = dx::actor::Inventory(player); item; item = dx::actor::Inventory(item)) {
        if (item->isA(dx::Name("Lockpick"))) {
            pick = item;
        }
    }
    REQUIRE(pick != nullptr);
    dx::vm::Call(player, dx::Name("PutInHand")).obj(pick).run();
    tick(*world, 15);
    dx::vm::Call(door, dx::Name("Frob")).obj(player).obj(pick).run();
    tick(*world, 240);
    CHECK(locked->toText(door->data + locked->offset) == "False");
    bool stillHasPick = false;
    for (dx::UObject* item = dx::actor::Inventory(player); item; item = dx::actor::Inventory(item)) {
        if (item->isA(dx::Name("Lockpick"))) {
            stillHasPick = true;
        }
    }
    CHECK_FALSE(stillHasPick);
    releaseWorld(world, "01_NYC_UNATCOIsland");
}

TEST_CASE("putting an item in hand does not close the open inventory screen", "[data]")
{
    std::unique_ptr<dx::World> world = freshWorld("01_NYC_UNATCOIsland");
    dx::UObject* player = world->player();
    dx::console::execute(player, "giveitem DeusEx.Lockpick");
    dx::console::execute(player, "giveitem DeusEx.Medkit");
    dx::vm::Call(player, dx::Name("ShowInventoryWindow")).run();
    tick(*world, 5);
    dx::UProperty* rootProperty = player->cls->findProperty(dx::Name("rootWindow"));
    dx::UObject* root = *reinterpret_cast<dx::UObject**>(player->data + rootProperty->offset);
    REQUIRE(root != nullptr);
    dx::vm::Call top(root, dx::Name("GetTopWindow"));
    REQUIRE(top.valid());
    top.run();
    dx::UObject* screen = *reinterpret_cast<dx::UObject**>(top.returnValue());
    REQUIRE(screen != nullptr);
    CHECK(screen->cls->name == dx::Name("PersonaScreenInventory"));
    for (dx::UObject* item = dx::actor::Inventory(player); item; item = dx::actor::Inventory(item)) {
        if (item->isA(dx::Name("Lockpick")) || item->isA(dx::Name("MedKit"))) {
            dx::vm::Call(player, dx::Name("PutInHand")).obj(item).run();
            tick(*world, 5);
        }
    }
    dx::vm::Call after(root, dx::Name("GetTopWindow"));
    after.run();
    CHECK(*reinterpret_cast<dx::UObject**>(after.returnValue()) == screen);
    CHECK_FALSE(screen->destroyed);
    releaseWorld(world, "01_NYC_UNATCOIsland");
}

TEST_CASE("shooting an explosive barrel destroys it and hurts a nearby player", "[data]")
{
    std::unique_ptr<dx::World> world = freshWorld("01_NYC_UNATCOIsland");
    dx::UObject* player = world->player();
    dx::UObject* barrel = findActor(*world, "Barrel0");
    REQUIRE(barrel != nullptr);
    dx::Vector barrelLocation = dx::actor::Location(barrel);
    dx::console::execute(player, "teleport 1433 -10144 -260 32768");
    tick(*world, 5);
    REQUIRE((dx::actor::Location(player) - barrelLocation).size2D() < 120.0f);
    int startHealth = dx::pawn::Health(player);
    dx::vm::Call damage(barrel, dx::Name("TakeDamage"));
    REQUIRE(damage.valid());
    damage.i(1000).obj(player).v(barrelLocation).v({}).n(dx::Name("Shot")).run();
    tick(*world, 60);
    CHECK((barrel->destroyed || dx::actor::bDeleteMe(barrel)));
    CHECK(dx::pawn::Health(player) < startHealth);
    releaseWorld(world, "01_NYC_UNATCOIsland");
}

TEST_CASE("killing a terrorist leaves a carcass whose items the player can take", "[data]")
{
    std::unique_ptr<dx::World> world = freshWorld("01_NYC_UNATCOIsland");
    dx::UObject* player = world->player();
    dx::UObject* terrorist = findActor(*world, "Terrorist1");
    REQUIRE(terrorist != nullptr);
    tick(*world, 30);
    REQUIRE(dx::actor::Inventory(terrorist) != nullptr);
    std::vector<dx::UObject*> existing;
    for (dx::UObject* a : world->actors) {
        if (a && !a->destroyed && a->isA(dx::Name("DeusExCarcass"))) {
            existing.push_back(a);
        }
    }
    dx::vm::Call damage(terrorist, dx::Name("TakeDamage"));
    REQUIRE(damage.valid());
    damage.i(150).obj(player).v(dx::actor::Location(terrorist)).v({}).n(dx::Name("Shot")).run();
    tick(*world, 150);
    CHECK(terrorist->destroyed);
    dx::UObject* carcass = nullptr;
    for (dx::UObject* a : world->actors) {
        if (a && !a->destroyed && a->isA(dx::Name("TerroristCarcass")) && std::find(existing.begin(), existing.end(), a) == existing.end()) {
            carcass = a;
        }
    }
    REQUIRE(carcass != nullptr);
    dx::Vector spot = dx::actor::Location(carcass);
    dx::console::execute(player, "teleport " + std::to_string(spot.x + 60) + " " + std::to_string(spot.y) + " " + std::to_string(spot.z + 30) + " 32768");
    dx::vm::Call(carcass, dx::Name("Frob")).obj(player).obj(nullptr).run();
    tick(*world, 5);
    bool gotItem = false;
    for (dx::UObject* item = dx::actor::Inventory(player); item; item = dx::actor::Inventory(item)) {
        if (item->isA(dx::Name("WeaponRifle")) || item->isA(dx::Name("Ammo3006")) || item->isA(dx::Name("WeaponCombatKnife")) || item->isA(dx::Name("TechGoggles"))) {
            gotItem = true;
        }
    }
    CHECK(gotItem);
    releaseWorld(world, "01_NYC_UNATCOIsland");
}

TEST_CASE("player picks up a light decoration and throws it", "[data]")
{
    std::unique_ptr<dx::World> world = freshWorld("01_NYC_UNATCOIsland");
    dx::UObject* player = world->player();
    dx::console::execute(player, "teleport -4300 10400 -259 32768");
    tick(*world, 5);
    dx::Vector start = dx::actor::Location(player);
    dx::UObject* box = world->spawn(dx::objects::findClass("DeusEx.BoxSmall"), nullptr, dx::Name(), start + dx::Vector { -60, 0, -30 }, {}, nullptr, false);
    REQUIRE(box != nullptr);
    tick(*world, 20);
    dx::Vector spot = dx::actor::Location(box);
    dx::console::execute(player, "lookat " + std::to_string(spot.x) + " " + std::to_string(spot.y) + " " + std::to_string(spot.z));
    tick(*world, 10);
    dx::UProperty* frobTarget = player->cls->findProperty(dx::Name("FrobTarget"));
    REQUIRE(*reinterpret_cast<dx::UObject**>(player->data + frobTarget->offset) == box);
    dx::vm::Call(player, dx::Name("GrabDecoration")).run();
    tick(*world, 10);
    dx::UProperty* carried = player->cls->findProperty(dx::Name("CarriedDecoration"));
    REQUIRE(*reinterpret_cast<dx::UObject**>(player->data + carried->offset) == box);
    dx::console::execute(player, "lookat -4600 10400 -200");
    tick(*world, 5);
    dx::vm::Call(player, dx::Name("DropDecoration")).run();
    CHECK(*reinterpret_cast<dx::UObject**>(player->data + carried->offset) == nullptr);
    CHECK(dx::actor::Physics(box) == 2);
    tick(*world, 30);
    CHECK(dx::actor::Location(box).x < start.x - 80.0f);
    releaseWorld(world, "01_NYC_UNATCOIsland");
}

TEST_CASE("a carried decoration stays carried while the mouse turns the player", "[data]")
{
    std::unique_ptr<dx::World> world = freshWorld("01_NYC_UNATCOIsland");
    dx::UObject* player = world->player();
    dx::console::execute(player, "teleport -4300 10400 -259 32768");
    tick(*world, 5);
    dx::Vector start = dx::actor::Location(player);
    dx::UObject* box = world->spawn(dx::objects::findClass("DeusEx.BoxSmall"), nullptr, dx::Name(), start + dx::Vector { -60, 0, -30 }, {}, nullptr, false);
    REQUIRE(box != nullptr);
    tick(*world, 20);
    dx::Vector spot = dx::actor::Location(box);
    dx::console::execute(player, "lookat " + std::to_string(spot.x) + " " + std::to_string(spot.y) + " " + std::to_string(spot.z));
    tick(*world, 10);
    dx::vm::Call(player, dx::Name("GrabDecoration")).run();
    tick(*world, 10);
    dx::UProperty* carried = player->cls->findProperty(dx::Name("CarriedDecoration"));
    REQUIRE(*reinterpret_cast<dx::UObject**>(player->data + carried->offset) == box);
    REQUIRE(dx::actor::Base(box) == player);
    int32_t startYaw = dx::actor::Rotation(player).yaw;
    for (int i = 0; i < 30; i++) {
        dx::console::key(dx::IK_MouseX, dx::IST_Axis, 20.0f);
        tick(*world, 1);
    }
    REQUIRE(dx::actor::Rotation(player).yaw != startYaw);
    CHECK(*reinterpret_cast<dx::UObject**>(player->data + carried->offset) == box);
    CHECK(dx::actor::Base(box) == player);
    CHECK(dx::actor::Physics(box) == 0);
    CHECK_FALSE(dx::actor::bCollideActors(box));
    int32_t boxYaw = dx::vectorRotation(dx::actor::Location(box) - dx::actor::Location(player)).yaw;
    int32_t offset = ((boxYaw & 65535) - (dx::actor::Rotation(player).yaw & 65535)) & 65535;
    CHECK((offset <= 3072 || offset >= 62463));
    releaseWorld(world, "01_NYC_UNATCOIsland");
}

TEST_CASE("a security camera spots the player and raises the alarm", "[data]")
{
    std::unique_ptr<dx::World> world = freshWorld("01_NYC_UNATCOIsland");
    dx::UObject* player = world->player();
    dx::UObject* camera = findActor(*world, "SecurityCamera3");
    REQUIRE(camera != nullptr);
    dx::UProperty* seen = camera->cls->findProperty(dx::Name("bPlayerSeen"));
    dx::UProperty* triggered = camera->cls->findProperty(dx::Name("bEventTriggered"));
    CHECK(seen->toText(camera->data + seen->offset) == "False");
    dx::console::execute(player, "teleport 191 223 -60 0");
    tick(*world, 180);
    CHECK(seen->toText(camera->data + seen->offset) == "True");
    CHECK(triggered->toText(camera->data + triggered->offset) == "True");
    REQUIRE(dx::actor::AmbientSound(camera) != nullptr);
    CHECK(dx::actor::AmbientSound(camera)->name == dx::Name("Klaxon2"));
    releaseWorld(world, "01_NYC_UNATCOIsland");
}

TEST_CASE("a patrolling terrorist reacts to a nearby explosion", "[data]")
{
    std::unique_ptr<dx::World> world = freshWorld("01_NYC_UNATCOIsland");
    dx::UObject* player = world->player();
    dx::UObject* crate = findActor(*world, "CrateExplosiveSmall10");
    dx::UObject* terrorist = findActor(*world, "Terrorist2");
    REQUIRE(crate != nullptr);
    REQUIRE(terrorist != nullptr);
    for (int i = 0; i < 60 && dx::vm::stateName(terrorist) != dx::Name("Patrolling"); i++) {
        dx::actor::LastRenderTime(terrorist) = world->timeSeconds;
        tick(*world, 1);
    }
    REQUIRE(dx::vm::stateName(terrorist) == dx::Name("Patrolling"));
    dx::actor::LastRenderTime(terrorist) = world->timeSeconds;
    dx::vm::Call damage(crate, dx::Name("TakeDamage"));
    damage.i(1000).obj(player).v(dx::actor::Location(crate)).v({}).n(dx::Name("Shot")).run();
    bool reacted = false;
    for (int i = 0; i < 90 && !reacted; i++) {
        tick(*world, 1);
        reacted = dx::vm::stateName(terrorist) != dx::Name("Patrolling");
    }
    INFO(dx::vm::stateName(terrorist).str());
    CHECK(reacted);
    releaseWorld(world, "01_NYC_UNATCOIsland");
}

TEST_CASE("a door's bounding box spans the faces that traces hit from both sides", "[data]")
{
    std::unique_ptr<dx::World> world = freshWorld("01_NYC_UNATCOIsland");
    dx::UObject* door = findActor(*world, "DeusExMover10");
    REQUIRE(door != nullptr);
    dx::CheckResult front;
    REQUIRE(world->lineCheck(front, { 1872, -1808, -60 }, { 1872, -1608, -60 }, {}, nullptr, dx::TRACE_Movers));
    REQUIRE(front.actor == door);
    dx::CheckResult back;
    REQUIRE(world->lineCheck(back, { 1872, -1608, -60 }, { 1872, -1808, -60 }, {}, nullptr, dx::TRACE_Movers));
    REQUIRE(back.actor == door);
    dx::vm::Call box(door, dx::Name("GetBoundingBox"));
    REQUIRE(box.valid());
    box.v({}).v({}).b(false).v(dx::actor::Location(door)).r(dx::actor::Rotation(door));
    box.run();
    dx::Vector minimum = *reinterpret_cast<dx::Vector*>(box.parameter(0));
    dx::Vector maximum = *reinterpret_cast<dx::Vector*>(box.parameter(1));
    CHECK(minimum.y == Catch::Approx(front.location.y).margin(1.0));
    CHECK(maximum.y == Catch::Approx(back.location.y).margin(1.0));
    CHECK(minimum.x <= 1872.0f);
    CHECK(maximum.x >= 1872.0f);
    CHECK(minimum.z <= -60.0f);
    CHECK(maximum.z >= -60.0f);
    releaseWorld(world, "01_NYC_UNATCOIsland");
}

TEST_CASE("a queued infolink transmission shows its own HUD window", "[data]")
{
    std::unique_ptr<dx::World> world = freshWorld("01_NYC_UNATCOIsland");
    dx::UObject* player = world->player();
    tick(*world, 30);
    dx::UObject* hud = objectProperty(objectProperty(player, "rootWindow"), "hud");
    REQUIRE(startInfoLink(player, "DL_GateEntrance"));
    dx::UObject* play = objectProperty(player, "dataLinkPlay");
    REQUIRE(play != nullptr);
    dx::UObject* firstWindow = objectProperty(hud, "infolink");
    REQUIRE(firstWindow != nullptr);
    tick(*world, 30);
    REQUIRE(startInfoLink(player, "DL_Top"));
    dx::UProperty* conName = dx::objects::findClass("ConSys.Conversation")->findProperty(dx::Name("conName"));
    REQUIRE(conName != nullptr);
    bool playingSecond = false;
    for (int i = 0; i < 900 && !playingSecond; i++) {
        tick(*world, 1);
        dx::UObject* con = objectProperty(play, "con");
        playingSecond = con && conName->toText(con->data + conName->offset) == "DL_Top" && dx::vm::stateName(play) == dx::Name("WaitForSpeech");
    }
    REQUIRE(playingSecond);
    CHECK(firstWindow->destroyed);
    dx::UObject* secondWindow = objectProperty(play, "datalink");
    REQUIRE(secondWindow != nullptr);
    CHECK_FALSE(secondWindow->destroyed);
    CHECK(objectProperty(hud, "infolink") == secondWindow);
    dx::UProperty* visible = secondWindow->cls->findProperty(dx::Name("bIsVisible"));
    CHECK(visible->toText(secondWindow->data + visible->offset) == "True");
    releaseWorld(world, "01_NYC_UNATCOIsland");
}

TEST_CASE("an infolink queued during a conversation shows its HUD window when the conversation ends", "[data]")
{
    std::unique_ptr<dx::World> world = freshWorld("01_NYC_UNATCOIsland");
    dx::UObject* player = world->player();
    tick(*world, 30);
    dx::UObject* hud = objectProperty(objectProperty(player, "rootWindow"), "hud");
    dx::UProperty* hudVisible = hud->cls->findProperty(dx::Name("bIsVisible"));
    dx::UObject* paul = nullptr;
    for (dx::UObject* a : world->actors) {
        if (a && !a->destroyed && a->isA(dx::Name("PaulDenton"))) {
            paul = a;
        }
    }
    REQUIRE(paul != nullptr);
    REQUIRE(startInfoLink(player, "DL_GateEntrance"));
    dx::UObject* firstWindow = objectProperty(hud, "infolink");
    REQUIRE(firstWindow != nullptr);
    tick(*world, 60);
    dx::Vector spot = dx::actor::Location(paul);
    dx::console::execute(player, "teleport " + std::to_string(spot.x + 80) + " " + std::to_string(spot.y) + " " + std::to_string(spot.z) + " 32768");
    dx::vm::Call conversation(player, dx::Name("StartConversationByName"));
    conversation.n(dx::Name("MeetPaul")).obj(paul).b(false).b(false);
    conversation.run();
    REQUIRE(*reinterpret_cast<uint32_t*>(conversation.returnValue()) != 0);
    dx::UObject* conPlay = objectProperty(player, "conPlay");
    REQUIRE(conPlay != nullptr);
    tick(*world, 30);
    REQUIRE(hudVisible->toText(hud->data + hudVisible->offset) == "False");
    startInfoLink(player, "DL_Top");
    tick(*world, 30);
    dx::UObject* play = objectProperty(player, "dataLinkPlay");
    REQUIRE(play != nullptr);
    REQUIRE(objectProperty(player, "conPlay") == conPlay);
    dx::UProperty* conName = dx::objects::findClass("ConSys.Conversation")->findProperty(dx::Name("conName"));
    dx::UObject* queued = objectProperty(play, "con");
    REQUIRE(queued != nullptr);
    REQUIRE(conName->toText(queued->data + conName->offset) == "DL_Top");
    dx::vm::Call(conPlay, dx::Name("TerminateConversation")).run();
    for (int i = 0; i < 300 && objectProperty(player, "conPlay"); i++) {
        tick(*world, 1);
        dx::extension::tick(1.0f / 30.0f);
    }
    REQUIRE(objectProperty(player, "conPlay") == nullptr);
    CHECK(firstWindow->destroyed);
    CHECK(hudVisible->toText(hud->data + hudVisible->offset) == "True");
    dx::UObject* window = objectProperty(play, "datalink");
    REQUIRE(window != nullptr);
    CHECK_FALSE(window->destroyed);
    CHECK(objectProperty(hud, "infolink") == window);
    dx::UProperty* windowVisible = window->cls->findProperty(dx::Name("bIsVisible"));
    CHECK(windowVisible->toText(window->data + windowVisible->offset) == "True");
    releaseWorld(world, "01_NYC_UNATCOIsland");
}

TEST_CASE("moving the player into a datalink trigger with SetLocation starts its transmission", "[data]")
{
    std::unique_ptr<dx::World> world = freshWorld("01_NYC_UNATCOIsland");
    dx::UObject* player = world->player();
    tick(*world, 5);
    dx::UObject* hud = objectProperty(objectProperty(player, "rootWindow"), "hud");
    dx::UObject* trigger = findActor(*world, "DataLinkTrigger0");
    REQUIRE(trigger != nullptr);
    dx::Vector start = dx::actor::Location(player);
    dx::Vector inside = dx::actor::Location(trigger);
    inside.z = start.z;
    REQUIRE((start - inside).size2D() > dx::actor::CollisionRadius(trigger) + dx::actor::CollisionRadius(player));
    auto touches = [](dx::UObject* actor, dx::UObject* other) {
        for (int i = 0; i < 4; i++) {
            if (dx::actor::Touching(actor, i) == other) {
                return true;
            }
        }
        return false;
    };
    REQUIRE(world->farMoveActor(player, inside, true, false));
    CHECK_FALSE(touches(player, trigger));
    CHECK(objectProperty(player, "dataLinkPlay") == nullptr);
    REQUIRE(world->farMoveActor(player, start, false, true));
    dx::objects::setEditorMode(true);
    bool movedInEditor = world->farMoveActor(player, inside, false, false);
    dx::objects::setEditorMode(false);
    REQUIRE(movedInEditor);
    CHECK_FALSE(touches(player, trigger));
    CHECK(objectProperty(player, "dataLinkPlay") == nullptr);
    REQUIRE(world->farMoveActor(player, start, false, true));
    dx::vm::Call move(player, dx::Name("SetLocation"));
    move.v(inside);
    move.run();
    REQUIRE(*reinterpret_cast<uint32_t*>(move.returnValue()) != 0);
    CHECK(touches(player, trigger));
    CHECK(touches(trigger, player));
    dx::UObject* play = objectProperty(player, "dataLinkPlay");
    REQUIRE(play != nullptr);
    dx::UProperty* conName = dx::objects::findClass("ConSys.Conversation")->findProperty(dx::Name("conName"));
    dx::UObject* con = objectProperty(play, "con");
    REQUIRE(con != nullptr);
    CHECK(conName->toText(con->data + conName->offset) == "DL_StartGame");
    CHECK(objectProperty(hud, "infolink") == objectProperty(play, "datalink"));
    CHECK(objectProperty(play, "datalink") != nullptr);
    releaseWorld(world, "01_NYC_UNATCOIsland");
}

TEST_CASE("player strafes along a ladder and drops only past its edge", "[data]")
{
    std::unique_ptr<dx::World> world = freshWorld("01_NYC_UNATCOIsland");
    dx::UObject* player = world->player();
    REQUIRE(player != nullptr);
    dx::console::execute(player, "teleport 6040 -1742 260 16384");
    tick(*world, 10);
    float startZ = dx::actor::Location(player).z;
    dx::pawn::ViewRotation(player).pitch = 8000;
    uint8_t forward = dx::console::keyFromName("W");
    dx::console::key(forward, dx::IST_Press, 0);
    tick(*world, 25);
    dx::console::key(forward, dx::IST_Release, 0);
    tick(*world, 10);
    dx::Vector held = dx::actor::Location(player);
    REQUIRE(held.z - startZ > 60.0f);
    uint8_t right = dx::console::keyFromName("D");
    dx::console::key(right, dx::IST_Press, 0);
    tick(*world, 2);
    dx::console::key(right, dx::IST_Release, 0);
    tick(*world, 10);
    dx::Vector strafed = dx::actor::Location(player);
    CHECK(std::abs(strafed.x - held.x) > 2.0f);
    CHECK(strafed.z == Catch::Approx(held.z).margin(1.0f));
    CHECK(dx::actor::Physics(player) == 1);
    dx::console::key(right, dx::IST_Press, 0);
    tick(*world, 60);
    dx::console::key(right, dx::IST_Release, 0);
    tick(*world, 30);
    CHECK(dx::actor::Location(player).z < held.z - 40.0f);
    releaseWorld(world, "01_NYC_UNATCOIsland");
}

TEST_CASE("player climbs the rung ladder out of the pit under the satcom hatch", "[data]")
{
    std::unique_ptr<dx::World> world = freshWorld("01_NYC_UNATCOIsland");
    dx::UObject* player = world->player();
    dx::UObject* hatch = findActor(*world, "DeusExMover7");
    REQUIRE(hatch != nullptr);
    REQUIRE(dx::actor::Tag(hatch) == dx::Name("satcomhatch"));
    dx::vm::Call(hatch, dx::Name("DoOpen")).run();
    tick(*world, 90);
    dx::console::execute(player, "teleport -6384 1460 -250 16384");
    tick(*world, 20);
    float floorZ = dx::actor::Location(player).z;
    REQUIRE(floorZ < -230.0f);
    dx::pawn::ViewRotation(player).pitch = 8000;
    uint8_t forward = dx::console::keyFromName("W");
    dx::console::key(forward, dx::IST_Press, 0);
    tick(*world, 20);
    dx::console::key(forward, dx::IST_Release, 0);
    float heldZ = dx::actor::Location(player).z;
    CHECK(heldZ > floorZ + 40.0f);
    CHECK(heldZ < -130.0f);
    tick(*world, 30);
    CHECK(dx::actor::Location(player).z == Catch::Approx(heldZ).margin(1.0f));
    dx::pawn::ViewRotation(player).pitch = 50000;
    dx::console::key(forward, dx::IST_Press, 0);
    tick(*world, 15);
    dx::console::key(forward, dx::IST_Release, 0);
    CHECK(dx::actor::Location(player).z < heldZ - 20.0f);
    dx::pawn::ViewRotation(player).pitch = 8000;
    dx::console::key(forward, dx::IST_Press, 0);
    tick(*world, 90);
    dx::console::key(forward, dx::IST_Release, 0);
    tick(*world, 10);
    dx::Vector surface = dx::actor::Location(player);
    CHECK(surface.y > 1503.0f);
    CHECK(surface.z == Catch::Approx(-80.3f).margin(2.0f));
    CHECK(dx::actor::Physics(player) == 1);
    releaseWorld(world, "01_NYC_UNATCOIsland");
}

TEST_CASE("the belt slot of the item in hand draws its selection border", "[data]")
{
    std::unique_ptr<dx::World> world = freshWorld("01_NYC_UNATCOIsland");
    dx::UObject* player = world->player();
    tick(*world, 5);
    dx::UObject* belt = objectProperty(objectProperty(objectProperty(player, "rootWindow"), "hud"), "belt");
    REQUIRE(belt != nullptr);
    auto slot = [&](int index) {
        return *reinterpret_cast<dx::UObject**>(belt->propertyAddress(dx::Name("objects"), index));
    };
    REQUIRE(objectProperty(slot(0), "item") == objectProperty(player, "KeyRing"));
    REQUIRE(objectProperty(player, "KeyRing") != nullptr);
    CHECK(dx::buttonwindow::bButtonPressed(slot(0)) == 0);
    dx::console::execute(player, "ActivateBelt 0");
    tick(*world, 60);
    REQUIRE(objectProperty(player, "inHand") == objectProperty(player, "KeyRing"));
    CHECK(dx::buttonwindow::bButtonPressed(slot(0)) != 0);
    CHECK(dx::buttonwindow::bButtonPressed(slot(1)) == 0);
    dx::console::execute(player, "PutInHand");
    tick(*world, 60);
    REQUIRE(objectProperty(player, "inHand") == nullptr);
    CHECK(dx::buttonwindow::bButtonPressed(slot(0)) == 0);
    releaseWorld(world, "01_NYC_UNATCOIsland");
}

TEST_CASE("the player's floor material comes from the mover being stood on", "[data]")
{
    std::unique_ptr<dx::World> world = freshWorld("01_NYC_UNATCOIsland");
    dx::UObject* player = world->player();
    dx::UObject* hatch = findActor(*world, "DeusExMover7");
    REQUIRE(hatch != nullptr);
    dx::console::execute(player, "teleport -6384 1420 -70 16384");
    tick(*world, 15);
    REQUIRE(dx::actor::Base(player) == hatch);
    dx::vm::Call call(player, dx::Name("GetFloorMaterial"));
    call.run();
    CHECK(reinterpret_cast<dx::Name*>(call.returnValue())->str() == "Mobile_Camp");
    releaseWorld(world, "01_NYC_UNATCOIsland");
}

TEST_CASE("a walking player goes down a flight of stairs without jumping", "[data]")
{
    std::unique_ptr<dx::World> world = freshWorld("01_NYC_UNATCOIsland");
    dx::UObject* player = world->player();
    dx::console::execute(player, "teleport 1313 1290 130 49152");
    tick(*world, 20);
    REQUIRE(dx::actor::Location(player).z == Catch::Approx(127.8f).margin(1.0f));
    uint8_t walk = dx::console::keyFromName("Shift");
    uint8_t forward = dx::console::keyFromName("W");
    dx::console::key(walk, dx::IST_Press, 0);
    dx::console::key(forward, dx::IST_Press, 0);
    tick(*world, 90);
    dx::console::key(forward, dx::IST_Release, 0);
    dx::console::key(walk, dx::IST_Release, 0);
    CHECK(dx::pawn::bIsWalking(player) == 1);
    CHECK(dx::actor::Location(player).z == Catch::Approx(-96.1f).margin(1.0f));
    CHECK(dx::actor::Physics(player) == 1);
    releaseWorld(world, "01_NYC_UNATCOIsland");
}

TEST_CASE("a crouching player walks off the edge of a crate", "[data]")
{
    std::unique_ptr<dx::World> world = freshWorld("01_NYC_UNATCOIsland");
    dx::UObject* player = world->player();
    dx::console::execute(player, "teleport 688 -395 -50 0");
    tick(*world, 20);
    REQUIRE(dx::actor::Location(player).z == Catch::Approx(-51.6f).margin(1.0f));
    uint8_t duck = dx::console::keyFromName("X");
    uint8_t forward = dx::console::keyFromName("W");
    dx::console::key(duck, dx::IST_Press, 0);
    dx::console::key(forward, dx::IST_Press, 0);
    tick(*world, 60);
    dx::console::key(forward, dx::IST_Release, 0);
    CHECK(dx::pawn::bIsWalking(player) == 1);
    dx::Vector location = dx::actor::Location(player);
    dx::console::key(duck, dx::IST_Release, 0);
    CHECK(location.x > 760.0f);
    CHECK(location.z == Catch::Approx(-123.2f).margin(1.0f));
    releaseWorld(world, "01_NYC_UNATCOIsland");
}

TEST_CASE("a terrorist that cannot jump walks right up to the edge of a crate without falling off", "[data]")
{
    std::unique_ptr<dx::World> world = freshWorld("01_NYC_UNATCOIsland");
    dx::UObject* terrorist = findActor(*world, "Terrorist2");
    REQUIRE(terrorist != nullptr);
    tick(*world, 10);
    dx::vm::gotoState(terrorist, dx::Name("Standing"));
    dx::vm::Call move(terrorist, dx::Name("SetLocation"));
    move.v({ 688, -395, -40 }).run();
    tick(*world, 20);
    REQUIRE(dx::actor::Location(terrorist).z == Catch::Approx(-51.6f).margin(1.0f));
    dx::pawn::bCanJump(terrorist) = 0;
    for (int i = 0; i < 60; i++) {
        dx::actor::Acceleration(terrorist) = { 400, 200, 0 };
        dx::actor::LastRenderTime(terrorist) = world->timeSeconds;
        dx::pawn::DesiredSpeed(terrorist) = 1.0f;
        tick(*world, 1);
    }
    dx::Vector location = dx::actor::Location(terrorist);
    CHECK(location.x == Catch::Approx(736.2f).margin(1.0f));
    CHECK(location.y == Catch::Approx(-370.9f).margin(1.0f));
    CHECK(location.z == Catch::Approx(-51.6f).margin(1.0f));
    CHECK(dx::actor::Physics(terrorist) == 1);
    releaseWorld(world, "01_NYC_UNATCOIsland");
}

TEST_CASE("an incapacitated terrorist flinches when shot but stays down until the effect ends, then goes after the shooter", "[data]")
{
    struct Case {
        const char* damageType;
        const char* state;
        const char* loop;
    };

    for (const Case& test : { Case { "Stunned", "Stunned", "Shocked" }, Case { "TearGas", "RubbingEyes", "RubEyes" } }) {
        INFO(test.damageType);
        std::unique_ptr<dx::World> world = freshWorld("01_NYC_UNATCOIsland");
        dx::UObject* player = world->player();
        dx::UObject* terrorist = findActor(*world, "Terrorist6");
        REQUIRE(terrorist != nullptr);
        auto stepFrames = [&](int frames) {
            for (int i = 0; i < frames; i++) {
                dx::actor::LastRenderTime(terrorist) = world->timeSeconds;
                dx::pawn::Health(player) = 100;
                tick(*world, 1);
            }
        };
        auto damage = [&](int amount, const dx::Vector& at, const char* type) {
            dx::vm::Call call(terrorist, dx::Name("TakeDamage"));
            call.i(amount).obj(player).v(at).v({}).n(dx::Name(type)).run();
        };
        stepFrames(30);
        dx::Vector center = dx::actor::Location(terrorist);
        damage(2, center, test.damageType);
        REQUIRE(dx::vm::stateName(terrorist) == dx::Name(test.state));
        stepFrames(60);
        float yaw = static_cast<float>(dx::actor::Rotation(terrorist).yaw) * dx::Pi / 32768.0f;
        float reach = dx::actor::CollisionRadius(terrorist);
        dx::Vector front = dx::actor::Location(terrorist) + dx::Vector { std::cos(yaw) * reach, std::sin(yaw) * reach, 10.0f };
        damage(2, front, "Shot");
        CHECK(dx::vm::stateName(terrorist) == dx::Name(test.state));
        CHECK(dx::actor::AnimSequence(terrorist) == dx::Name("HitTorso"));
        stepFrames(45);
        CHECK(dx::vm::stateName(terrorist) == dx::Name(test.state));
        CHECK(dx::actor::AnimSequence(terrorist) == dx::Name(test.loop));
        int framesDown = 105;
        while (framesDown < 900 && dx::vm::stateName(terrorist) == dx::Name(test.state)) {
            stepFrames(1);
            framesDown++;
        }
        CHECK(framesDown >= 450);
        CHECK(framesDown < 900);
        CHECK(dx::pawn::Enemy(terrorist) == player);
        CHECK(dx::vm::stateName(terrorist) == dx::Name("Attacking"));
        releaseWorld(world, "01_NYC_UNATCOIsland");
    }
}

TEST_CASE("with vanilla bug fixes off a stunned terrorist attacks as soon as it is shot", "[data]")
{
    std::unique_ptr<dx::World> world = freshWorld("01_NYC_UNATCOIsland");
    std::string section = dx::config::system().get("Engine.Engine", "GameEngine").value_or("DeusEx.DeusExGameEngine");
    dx::config::system().set(section, "FixVanillaBugs", "False");
    dx::deusex::applyVanillaFixes();
    dx::UObject* player = world->player();
    dx::UObject* terrorist = findActor(*world, "Terrorist6");
    REQUIRE(terrorist != nullptr);
    tick(*world, 30);
    dx::vm::Call stun(terrorist, dx::Name("TakeDamage"));
    stun.i(2).obj(player).v(dx::actor::Location(terrorist)).v({}).n(dx::Name("Stunned")).run();
    REQUIRE(dx::vm::stateName(terrorist) == dx::Name("Stunned"));
    tick(*world, 30);
    dx::vm::Call shot(terrorist, dx::Name("TakeDamage"));
    shot.i(2).obj(player).v(dx::actor::Location(terrorist)).v({}).n(dx::Name("Shot")).run();
    CHECK(dx::vm::stateName(terrorist) == dx::Name("Attacking"));
    dx::config::system().set(section, "FixVanillaBugs", "True");
    dx::deusex::applyVanillaFixes();
    releaseWorld(world, "01_NYC_UNATCOIsland");
}

TEST_CASE("the Smuggler's stash mirror shatters into glass", "[data]")
{
    std::unique_ptr<dx::World> world = freshWorld("02_NYC_Smug");
    dx::UObject* mirror = findActor(*world, "DeusExMover7");
    REQUIRE(mirror != nullptr);
    dx::vm::Call shot(mirror, dx::Name("TakeDamage"));
    shot.i(100).obj(world->player()).v(dx::actor::Location(mirror)).v({}).n(dx::Name("Shot")).run();
    tick(*world, 1);
    int glass = 0;
    int wood = 0;
    for (dx::UObject* a : world->actors) {
        if (a && !a->destroyed && a->cls->name == dx::Name("GlassFragment")) {
            glass++;
        }
        if (a && !a->destroyed && a->cls->name == dx::Name("WoodFragment")) {
            wood++;
        }
    }
    CHECK(glass == 16);
    CHECK(wood == 0);
    releaseWorld(world, "02_NYC_Smug");
}

TEST_CASE("player climbs out of the flooded training corridor onto the far ledge", "[data]")
{
    std::unique_ptr<dx::World> world = freshWorld("00_Training");
    dx::UObject* player = world->player();
    REQUIRE(player != nullptr);
    dx::console::execute(player, "teleport 6380 -4011 -90 0");
    tick(*world, 20);
    REQUIRE(dx::actor::Physics(player) == 3);
    dx::pawn::ViewRotation(player).pitch = 6000;
    uint8_t forward = dx::console::keyFromName("W");
    uint8_t jump = dx::console::keyFromName("Space");
    dx::console::key(forward, dx::IST_Press, 0);
    dx::console::key(jump, dx::IST_Press, 0);
    tick(*world, 90);
    dx::console::key(forward, dx::IST_Release, 0);
    dx::console::key(jump, dx::IST_Release, 0);
    tick(*world, 30);
    dx::Vector landed = dx::actor::Location(player);
    CHECK(landed.x > 6450.0f);
    CHECK(landed.z > -40.0f);
    CHECK(dx::actor::Physics(player) == 1);
    CHECK(dx::vm::stateName(player) == "PlayerWalking");
    releaseWorld(world, "00_Training");
}

TEST_CASE("player dropping into the training pool stops just under the surface", "[data]")
{
    std::unique_ptr<dx::World> world = freshWorld("00_Training");
    dx::UObject* player = world->player();
    REQUIRE(player != nullptr);
    dx::console::execute(player, "teleport 6405 -4011 120 0");
    float lowest = 1e9f;
    float fastest = 0;
    for (int i = 0; i < 45; i++) {
        tick(*world, 1);
        lowest = std::min(lowest, dx::actor::Location(player).z);
        fastest = std::min(fastest, dx::actor::Velocity(player).z);
    }
    CHECK(dx::actor::Physics(player) == 3);
    CHECK(lowest > -106.0f);
    CHECK(lowest < -90.0f);
    CHECK(fastest > -600.0f);
    CHECK(dx::actor::Location(player).z > lowest + 2.0f);
    releaseWorld(world, "00_Training");
}

TEST_CASE("civilians in the Free Clinic run away from a gunshot", "[data]")
{
    std::unique_ptr<dx::World> world = freshWorld("02_NYC_FreeClinic");
    dx::UObject* player = world->player();
    REQUIRE(player != nullptr);
    dx::console::execute(player, "teleport 573 -168 -272 0");
    tick(*world, 60);
    std::vector<std::pair<dx::UObject*, dx::Vector>> civilians;
    for (dx::UObject* a : world->actors) {
        if (a && !a->destroyed && a->isA(dx::Name("ScriptedPawn"))) {
            civilians.emplace_back(a, dx::actor::Location(a));
        }
    }
    REQUIRE(civilians.size() > 10);
    for (const char* event : { "WeaponFire", "LoudNoise" }) {
        dx::vm::Call send(player, dx::Name("AISendEvent"));
        send.n(dx::Name(event)).byte(1).f(1.0f).f(800.0f).run();
    }
    tick(*world, 180);
    int fleeing = 0;
    for (const auto& [civilian, start] : civilians) {
        if (civilian->destroyed || dx::vm::stateName(civilian) != "Fleeing") {
            continue;
        }
        fleeing++;
        dx::Vector moved = dx::actor::Location(civilian) - start;
        CHECK(std::sqrt(moved.sizeSquared()) > 150.0f);
    }
    CHECK(fleeing > 0);
    releaseWorld(world, "02_NYC_FreeClinic");
}

TEST_CASE("the vision augmentation draws NPCs glowing and gives them their own look back", "[data]")
{
    std::unique_ptr<dx::World> world = freshWorld("02_NYC_FreeClinic");
    dx::UObject* player = world->player();
    REQUIRE(player != nullptr);
    constexpr uint8_t normalStyle = 1;
    constexpr uint8_t translucentStyle = 3;
    tick(*world, 30);
    dx::UObject* npc = findActor(*world, "BumMale2");
    REQUIRE(npc != nullptr);
    std::vector<dx::UObject*> skins = skinsOf(npc);
    REQUIRE(skins[1] != nullptr);
    uint8_t style = dx::actor::Style(npc);
    float scaleGlow = dx::actor::ScaleGlow(npc);
    float drawScale = dx::actor::DrawScale(npc);
    REQUIRE(style == normalStyle);
    REQUIRE_FALSE(dx::actor::bUnlit(npc));

    dx::UObject* display = objectProperty(objectProperty(objectProperty(player, "rootWindow"), "hud"), "augDisplay");
    REQUIRE(display != nullptr);
    *reinterpret_cast<uint32_t*>(display->propertyAddress(dx::Name("bVisionActive"))) = 1;
    *reinterpret_cast<int32_t*>(display->propertyAddress(dx::Name("visionLevel"))) = 3;
    *reinterpret_cast<float*>(display->propertyAddress(dx::Name("visionLevelValue"))) = 100000.0f;

    int draws = 0;
    dx::extension::setActorDrawer([&](dx::Canvas2D&, const dx::extension::ActorDrawRequest& request) {
        if (request.actor != npc) {
            return;
        }
        draws++;
        CHECK(dx::actor::Style(npc) == translucentStyle);
        CHECK(dx::actor::bUnlit(npc));
        CHECK(dx::actor::ScaleGlow(npc) == 2.0f);
        CHECK(dx::actor::DrawScale(npc) == drawScale);
        REQUIRE(dx::actor::MultiSkins(npc, 1) != nullptr);
        CHECK(dx::actor::MultiSkins(npc, 1)->name == dx::Name("WhiteStatic"));
    });
    BlankCanvas canvas;
    dx::extension::render(canvas);
    dx::extension::render(canvas);
    dx::extension::setActorDrawer(nullptr);
    CHECK(draws == 2);
    CHECK(skinsOf(npc) == skins);
    CHECK(dx::actor::Style(npc) == style);
    CHECK_FALSE(dx::actor::bUnlit(npc));
    CHECK(dx::actor::ScaleGlow(npc) == scaleGlow);
    CHECK(dx::actor::DrawScale(npc) == drawScale);
    releaseWorld(world, "02_NYC_FreeClinic");
}

TEST_CASE("GC DrawActor multiplies the draw scale and overrides every skin for one draw", "[data]")
{
    std::unique_ptr<dx::World> world = freshWorld("02_NYC_FreeClinic");
    dx::UObject* npc = findActor(*world, "BumMale2");
    REQUIRE(npc != nullptr);
    std::vector<dx::UObject*> skins = skinsOf(npc);
    dx::UObject* skin = dx::objects::loadObject("Extension.Solid", nullptr);
    REQUIRE(skin != nullptr);
    REQUIRE(skins[0] != skin);
    dx::actor::DrawScale(npc) = 1.5f;

    int draws = 0;
    dx::extension::setActorDrawer([&](dx::Canvas2D&, const dx::extension::ActorDrawRequest& request) {
        draws++;
        CHECK(request.actor == npc);
        CHECK(dx::actor::DrawScale(npc) == 3.0f);
        CHECK(skinsOf(npc) == std::vector<dx::UObject*>(9, skin));
    });
    BlankCanvas canvas;
    dx::extension::state().canvas = &canvas;
    dx::vm::Call(dx::extension::sharedGC(), dx::Name("DrawActor")).obj(npc).b(false).b(false).b(true).f(2.0f).f(1.0f).obj(skin).run();
    dx::extension::state().canvas = nullptr;
    dx::extension::setActorDrawer(nullptr);
    CHECK(draws == 1);
    CHECK(dx::actor::DrawScale(npc) == 1.5f);
    CHECK(skinsOf(npc) == skins);
    releaseWorld(world, "02_NYC_FreeClinic");
}

TEST_CASE("the ghost cheat flies through walls and the space outside the level", "[data]")
{
    std::unique_ptr<dx::World> world = freshWorld("02_NYC_FreeClinic");
    dx::UObject* player = world->player();
    REQUIRE(player != nullptr);
    dx::console::execute(player, "teleport 573 -168 -272 0");
    tick(*world, 30);
    dx::playerpawn::bCheatsEnabled(player) = 1;
    dx::console::execute(player, "ghost");
    REQUIRE(dx::vm::stateName(player) == dx::Name("CheatFlying"));
    REQUIRE_FALSE(dx::actor::bCollideWorld(player));
    auto outside = [&]() {
        return reinterpret_cast<dx::PointRegion*>(dx::actor::Region(player))->zoneNumber == 0;
    };
    uint8_t forward = dx::console::keyFromName("W");
    dx::console::key(forward, dx::IST_Press, 0);
    float insideStep = 0;
    for (int i = 0; i < 600 && !outside(); i++) {
        dx::Vector before = dx::actor::Location(player);
        tick(*world, 1);
        insideStep = (dx::actor::Location(player) - before).size();
    }
    REQUIRE(outside());
    REQUIRE(insideStep > 5.0f);
    dx::Vector entered = dx::actor::Location(player);
    tick(*world, 30);
    dx::console::key(forward, dx::IST_Release, 0);
    CHECK((dx::actor::Location(player) - entered).size() == Catch::Approx(30.0f * insideStep).epsilon(0.05));
    int32_t yaw = dx::pawn::ViewRotation(player).yaw;
    dx::console::key(dx::IK_MouseX, dx::IST_Axis, 20.0f);
    tick(*world, 1);
    CHECK(dx::pawn::ViewRotation(player).yaw != yaw);
    releaseWorld(world, "02_NYC_FreeClinic");
}

TEST_CASE("Ford Schick's rescue is remembered through mission 8", "[data]")
{
    setVanillaFixes(true);
    CHECK(rescueLastsUntilMission(8, false));
    CHECK_FALSE(rescueLastsUntilMission(9, false));
    CHECK_FALSE(rescueLastsUntilMission(4, true));
}

TEST_CASE("a rescued Ford Schick meets the player at the Smuggler's in missions 4 and 8", "[data]")
{
    setVanillaFixes(true);
    CHECK(fordMeetsPlayer("04_NYC_Smug", true));
    CHECK_FALSE(fordMeetsPlayer("04_NYC_Smug", false));
    CHECK(fordMeetsPlayer("08_NYC_Smug", true));
    CHECK_FALSE(fordMeetsPlayer("08_NYC_Smug", false));
}

TEST_CASE("with vanilla bug fixes off Ford Schick's rescue is forgotten after mission 2", "[data]")
{
    setVanillaFixes(false);
    CHECK_FALSE(rescueLastsUntilMission(4, false));
    CHECK_FALSE(fordMeetsPlayer("04_NYC_Smug", true));
    setVanillaFixes(true);
}

TEST_CASE("Ford Schick gives the player an augmentation upgrade in mission 8", "[data]")
{
    setVanillaFixes(true);
    CHECK(fordGivesUpgrade());
    setVanillaFixes(false);
    CHECK_FALSE(fordGivesUpgrade());
    setVanillaFixes(true);
}

TEST_CASE("Smuggler gives a discount in mission 4 only if Ford Schick was rescued", "[data]")
{
    setVanillaFixes(true);
    CHECK(smugglerOffers(true) == std::vector<std::string> { "I'll take the range mod for 800.", "Here's 750 for the napalm canister.", "500 for an extended clip?  Sure.", "Not interested." });
    CHECK(smugglerOffers(false) == std::vector<std::string> { "I'll give you 2400 for the range mod.", "How about you give me the napalm canister for 2250?", "Sell me the extended clip for 1500.", "Not interested." });
}
