#define SDL_MAIN_HANDLED

#include "core/objects.h"
#include "engine/bsp.h"
#include "engine/props_engine.h"
#include "engine/resources.h"
#include "engine/world.h"
#include "render/scene_renderer.h"

#include <SDL.h>
#include <catch_amalgamated.hpp>
#include <glad/gl.h>

#include <cmath>
#include <cstdlib>
#include <vector>

namespace {
    constexpr int frameWidth = 640;
    constexpr int frameHeight = 480;

    struct OffscreenContext {
        SDL_Window* window = nullptr;
        SDL_GLContext context = nullptr;

        OffscreenContext()
        {
            SDL_SetMainReady();
            if (SDL_InitSubSystem(SDL_INIT_VIDEO) != 0) {
                return;
            }
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
            SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
            window = SDL_CreateWindow("scene", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED, frameWidth, frameHeight, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
            if (!window) {
                return;
            }
            context = SDL_GL_CreateContext(window);
            if (context && !gladLoadGL(reinterpret_cast<GLADloadfunc>(SDL_GL_GetProcAddress))) {
                SDL_GL_DeleteContext(context);
                context = nullptr;
            }
        }

        ~OffscreenContext()
        {
            if (context) {
                SDL_GL_DeleteContext(context);
            }
            if (window) {
                SDL_DestroyWindow(window);
            }
            SDL_QuitSubSystem(SDL_INIT_VIDEO);
        }

        OffscreenContext(const OffscreenContext&) = delete;
        OffscreenContext& operator=(const OffscreenContext&) = delete;
    };

    std::vector<uint8_t> render(dx::SceneRenderer& renderer, dx::World& world, const dx::Vector& eye, const dx::Rotator& rotation, double time)
    {
        renderer.setOptions(dx::RenderOptions {});
        renderer.setTime(time);
        renderer.beginFrame(frameWidth, frameHeight);
        renderer.drawScene(world.level, world.actors, eye, rotation, 90.0f, world.player());
        renderer.endFrame();
        std::vector<uint8_t> rgba;
        int width = 0;
        int height = 0;
        renderer.readPixels(rgba, width, height);
        CHECK(glGetError() == GL_NO_ERROR);
        return rgba;
    }

    bool differs(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b, size_t pixel)
    {
        int difference = std::abs(a[pixel * 4] - b[pixel * 4]) + std::abs(a[pixel * 4 + 1] - b[pixel * 4 + 1]) + std::abs(a[pixel * 4 + 2] - b[pixel * 4 + 2]);
        return difference > 30;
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
}

TEST_CASE("the animated lights on the Graveyard machine mover change over time", "[data]")
{
    OffscreenContext gl;
    REQUIRE(gl.context != nullptr);
    dx::engine::initialize(DEUSEX_GAME_DATA);
    dx::objects::unloadPackage(dx::Name("09_NYC_Graveyard"));
    dx::World world;
    REQUIRE(world.loadMap("09_NYC_Graveyard"));
    dx::UObject* machine = findActor(world, "BreakableWall1");
    REQUIRE(machine != nullptr);
    dx::Vector eye { 1013, 728, 96 };
    dx::Rotator rotation { 0, 0, 0 };

    dx::SceneRenderer renderer;
    std::vector<uint8_t> first = render(renderer, world, eye, rotation, 1.0);
    dx::actor::bHidden(machine) = 1;
    std::vector<uint8_t> hidden = render(renderer, world, eye, rotation, 1.0);
    dx::actor::bHidden(machine) = 0;
    std::vector<size_t> machinePixels;
    for (size_t pixel = 0; pixel < first.size() / 4; pixel++) {
        if (differs(first, hidden, pixel)) {
            machinePixels.push_back(pixel);
        }
    }
    REQUIRE(machinePixels.size() > 1000);

    int changed = 0;
    for (int step = 1; step <= 20; step++) {
        std::vector<uint8_t> later = render(renderer, world, eye, rotation, 1.0 + step * 0.05);
        for (size_t pixel : machinePixels) {
            if (differs(first, later, pixel)) {
                changed++;
            }
        }
    }
    CHECK(changed > 500);
    dx::objects::unloadPackage(dx::Name("09_NYC_Graveyard"));
}

TEST_CASE("the force field movers around the 747 augmentation canister animate their fire texture", "[data]")
{
    OffscreenContext gl;
    REQUIRE(gl.context != nullptr);
    dx::engine::initialize(DEUSEX_GAME_DATA);
    dx::objects::unloadPackage(dx::Name("03_NYC_747"));
    dx::World world;
    REQUIRE(world.loadMap("03_NYC_747"));
    std::vector<dx::UObject*> fields;
    for (const char* name : { "DeusExMover13", "DeusExMover14", "DeusExMover15", "DeusExMover16" }) {
        dx::UObject* field = findActor(world, name);
        REQUIRE(field != nullptr);
        fields.push_back(field);
    }
    dx::Vector eye { -320, -690, 218 };
    dx::Rotator rotation { 63000, 32768, 0 };

    dx::SceneRenderer renderer;
    std::vector<uint8_t> earlier;
    std::vector<uint8_t> shown;
    for (int step = 0; step < 60; step++) {
        if (step == 40) {
            earlier = shown;
        }
        shown = render(renderer, world, eye, rotation, 1.0 + step / 30.0);
    }
    for (dx::UObject* field : fields) {
        dx::actor::bHidden(field) = 1;
    }
    std::vector<uint8_t> hidden = render(renderer, world, eye, rotation, 1.0 + 59 / 30.0);

    int fieldPixels = 0;
    int shimmering = 0;
    for (size_t pixel = 0; pixel < shown.size() / 4; pixel++) {
        if (!differs(shown, hidden, pixel)) {
            continue;
        }
        fieldPixels++;
        if (differs(shown, earlier, pixel)) {
            shimmering++;
        }
    }
    REQUIRE(fieldPixels > 5000);
    CHECK(shimmering > 1000);
    dx::objects::unloadPackage(dx::Name("03_NYC_747"));
}

TEST_CASE("the translucent mirror trap door in the intro does not darken the floor reflection under it", "[data]")
{
    OffscreenContext gl;
    REQUIRE(gl.context != nullptr);
    dx::engine::initialize(DEUSEX_GAME_DATA);
    dx::objects::unloadPackage(dx::Name("00_Intro"));
    dx::World world;
    REQUIRE(world.loadMap("00_Intro"));
    dx::UObject* trapDoor = findActor(world, "DeusExMover0");
    REQUIRE(trapDoor != nullptr);
    REQUIRE(dx::actor::Tag(trapDoor) == dx::Name("trap_door"));
    dx::Vector eye { 0.2f, -2665.07f, 88.77f };
    dx::Rotator rotation { 56992, -16440, 0 };

    dx::SceneRenderer renderer;
    std::vector<uint8_t> shown = render(renderer, world, eye, rotation, 1.0);
    dx::actor::bHidden(trapDoor) = 1;
    std::vector<uint8_t> hidden = render(renderer, world, eye, rotation, 1.0);

    int changed = 0;
    for (size_t pixel = 0; pixel < shown.size() / 4; pixel++) {
        if (differs(shown, hidden, pixel)) {
            changed++;
        }
    }
    CHECK(changed < 100);
    dx::objects::unloadPackage(dx::Name("00_Intro"));
}

TEST_CASE("the lit bulletproof glass on Liberty Island does not darken the room behind it", "[data]")
{
    OffscreenContext gl;
    REQUIRE(gl.context != nullptr);
    dx::engine::initialize(DEUSEX_GAME_DATA);
    dx::objects::unloadPackage(dx::Name("01_NYC_UNATCOIsland"));
    dx::World world;
    REQUIRE(world.loadMap("01_NYC_UNATCOIsland"));
    dx::Vector eye { 2350, -1450, 40 };
    dx::Rotator rotation { 0, 49152, 0 };

    std::vector<uint8_t> shown;
    {
        dx::SceneRenderer renderer;
        shown = render(renderer, world, eye, rotation, 1.0);
    }
    int glassSurfaces = 0;
    for (dx::BspSurf& surf : world.level->model->surfs) {
        if (surf.texture && surf.texture->name == dx::Name("bulltprftrans_a")) {
            REQUIRE(surf.lightMap >= 0);
            surf.polyFlags |= dx::bsp::PF_Invisible;
            glassSurfaces++;
        }
    }
    REQUIRE(glassSurfaces > 0);
    std::vector<uint8_t> hidden;
    {
        dx::SceneRenderer renderer;
        hidden = render(renderer, world, eye, rotation, 1.0);
    }

    int glassPixels = 0;
    int darkened = 0;
    for (size_t pixel = 0; pixel < shown.size() / 4; pixel++) {
        int shownSum = shown[pixel * 4] + shown[pixel * 4 + 1] + shown[pixel * 4 + 2];
        int hiddenSum = hidden[pixel * 4] + hidden[pixel * 4 + 1] + hidden[pixel * 4 + 2];
        if (differs(shown, hidden, pixel)) {
            glassPixels++;
        }
        if (hiddenSum - shownSum > 30) {
            darkened++;
        }
    }
    REQUIRE(glassPixels > 1000);
    CHECK(darkened == 0);
    dx::objects::unloadPackage(dx::Name("01_NYC_UNATCOIsland"));
}

TEST_CASE("NPCs in view are marked rendered by the first frame after a map loads", "[data]")
{
    OffscreenContext gl;
    REQUIRE(gl.context != nullptr);
    dx::engine::initialize(DEUSEX_GAME_DATA);
    dx::objects::unloadPackage(dx::Name("02_NYC_FreeClinic"));
    {
        dx::World world;
        REQUIRE(world.loadMap("02_NYC_FreeClinic"));
        dx::UObject* player = world.player();
        REQUIRE(player != nullptr);
        dx::UObject* inView = findActor(world, "BumMale2");
        dx::UObject* outOfView = findActor(world, "BumMale7");
        REQUIRE(inView != nullptr);
        REQUIRE(outOfView != nullptr);
        dx::Vector eye = dx::actor::Location(player) + dx::Vector { 0, 0, dx::pawn::EyeHeight(player) };

        dx::SceneRenderer renderer;
        render(renderer, world, eye, dx::pawn::ViewRotation(player), 0.0);
        CHECK(dx::actor::LastRenderTime(inView) == 0.0f);
        CHECK(dx::actor::LastRenderTime(outOfView) < 0.0f);
    }
    dx::objects::unloadPackage(dx::Name("02_NYC_FreeClinic"));
}

TEST_CASE("grated catwalk render bug", "[data]")
{
    OffscreenContext gl;
    REQUIRE(gl.context != nullptr);
    dx::engine::initialize(DEUSEX_GAME_DATA);
    dx::objects::unloadPackage(dx::Name("06_HongKong_Storage"));
    dx::World world;
    REQUIRE(world.loadMap("06_HongKong_Storage"));
    dx::UObject* catwalk = findActor(world, "BreakableWall2");
    REQUIRE(catwalk != nullptr);
    dx::Vector eye { -296, 0, -40 };
    dx::Rotator rotation { -16000, 0, 0 };

    dx::SceneRenderer renderer;
    std::vector<uint8_t> shown = render(renderer, world, eye, rotation, 1.0);
    dx::actor::bHidden(catwalk) = 1;
    std::vector<uint8_t> hidden = render(renderer, world, eye, rotation, 1.0);
    dx::actor::bHidden(catwalk) = 0;
    int changed = 0;
    for (int y = frameHeight / 2 - 50; y < frameHeight / 2 + 50; y++) {
        for (int x = frameWidth / 2 - 50; x < frameWidth / 2 + 50; x++) {
            if (differs(shown, hidden, static_cast<size_t>(y * frameWidth + x))) {
                changed++;
            }
        }
    }
    CHECK(changed > 2000);
    dx::objects::unloadPackage(dx::Name("06_HongKong_Storage"));
}

TEST_CASE("an actor drawn over the scene without a depth clear shows through walls", "[data]")
{
    OffscreenContext gl;
    REQUIRE(gl.context != nullptr);
    dx::engine::initialize(DEUSEX_GAME_DATA);
    dx::objects::unloadPackage(dx::Name("02_NYC_FreeClinic"));
    dx::World world;
    REQUIRE(world.loadMap("02_NYC_FreeClinic"));
    dx::UObject* player = world.player();
    REQUIRE(player != nullptr);
    std::vector<dx::UObject*> pawns;
    for (dx::UObject* a : world.actors) {
        if (a && !a->destroyed && a->isA(dx::Name("ScriptedPawn"))) {
            pawns.push_back(a);
        }
    }
    dx::Vector eye;
    dx::UObject* npc = nullptr;
    for (dx::UObject* viewer : pawns) {
        for (dx::UObject* target : pawns) {
            dx::Vector from = dx::actor::Location(viewer);
            dx::Vector to = dx::actor::Location(target);
            if (!npc && (to - from).size() > 200.0f && (to - from).size() < 600.0f && !world.multiLineCheck(from, to, {}, nullptr, dx::TRACE_Level | dx::TRACE_LevelGeometry).empty()) {
                eye = from;
                npc = target;
                dx::actor::bHidden(viewer) = 1;
            }
        }
    }
    REQUIRE(npc != nullptr);
    dx::Vector toNpc = dx::actor::Location(npc) - eye;
    constexpr float unitsPerRadian = 32768.0f / 3.14159265f;
    dx::Rotator rotation { static_cast<int32_t>(std::atan2(toNpc.z, toNpc.size2D()) * unitsPerRadian), static_cast<int32_t>(std::atan2(toNpc.y, toNpc.x) * unitsPerRadian), 0 };
    dx::actor::bUnlit(npc) = 1;
    dx::actor::ScaleGlow(npc) = 2.0f;

    dx::SceneRenderer renderer;
    std::vector<uint8_t> plain = render(renderer, world, eye, rotation, 1.0);
    renderer.beginFrame(frameWidth, frameHeight);
    renderer.drawScene(world.level, world.actors, eye, rotation, 90.0f, player);
    renderer.drawActorOverlay(npc, eye, rotation, 90.0f, false);
    renderer.endFrame();
    std::vector<uint8_t> overlaid;
    int width = 0;
    int height = 0;
    renderer.readPixels(overlaid, width, height);
    int changed = 0;
    for (size_t pixel = 0; pixel < plain.size() / 4; pixel++) {
        if (differs(plain, overlaid, pixel)) {
            changed++;
        }
    }
    CHECK(changed > 100);
    dx::objects::unloadPackage(dx::Name("02_NYC_FreeClinic"));
}
