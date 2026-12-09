#define SDL_MAIN_HANDLED

#include "core/objects.h"
#include "deusex/deusex.h"
#include "engine/props_engine.h"
#include "engine/resources.h"
#include "engine/world.h"
#include "render/procedural.h"
#include "render/scene_renderer.h"

#include <SDL.h>
#include <catch_amalgamated.hpp>
#include <glad/gl.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace {
    constexpr int sweepWidth = 320;
    constexpr int sweepHeight = 240;
    constexpr uint32_t invisibleFlag = 0x00000001;
    constexpr uint32_t translucentFlag = 0x00000004;
    constexpr uint32_t modulatedFlag = 0x00000040;
    constexpr uint32_t mirroredFlag = 0x08000000;

    struct SweepContext {
        SDL_Window* window = nullptr;
        SDL_GLContext context = nullptr;

        SweepContext()
        {
            SDL_SetMainReady();
            if (SDL_InitSubSystem(SDL_INIT_VIDEO) != 0) {
                return;
            }
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
            SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
            window = SDL_CreateWindow("sweep", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED, sweepWidth, sweepHeight, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
            if (!window) {
                return;
            }
            context = SDL_GL_CreateContext(window);
            if (context && !gladLoadGL(reinterpret_cast<GLADloadfunc>(SDL_GL_GetProcAddress))) {
                SDL_GL_DeleteContext(context);
                context = nullptr;
            }
        }

        ~SweepContext()
        {
            if (context) {
                SDL_GL_DeleteContext(context);
            }
            if (window) {
                SDL_DestroyWindow(window);
            }
            SDL_QuitSubSystem(SDL_INIT_VIDEO);
        }

        SweepContext(const SweepContext&) = delete;
        SweepContext& operator=(const SweepContext&) = delete;
    };

    struct View {
        dx::Vector eye;
        dx::Rotator rotation;
    };

    std::vector<uint8_t> renderView(dx::SceneRenderer& renderer, dx::World& world, const View& view, double time)
    {
        renderer.setOptions(dx::RenderOptions {});
        renderer.setTime(time);
        renderer.beginFrame(sweepWidth, sweepHeight);
        renderer.drawScene(world.level, world.actors, view.eye, view.rotation, 90.0f, world.player());
        renderer.endFrame();
        std::vector<uint8_t> rgba;
        int width = 0;
        int height = 0;
        renderer.readPixels(rgba, width, height);
        return rgba;
    }

    int brightness(const std::vector<uint8_t>& image, size_t pixel)
    {
        return image[pixel * 4] + image[pixel * 4 + 1] + image[pixel * 4 + 2];
    }

    bool differs(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b, size_t pixel)
    {
        int difference = std::abs(a[pixel * 4] - b[pixel * 4]) + std::abs(a[pixel * 4 + 1] - b[pixel * 4 + 1]) + std::abs(a[pixel * 4 + 2] - b[pixel * 4 + 2]);
        return difference > 30;
    }

    float blackFraction(const std::vector<uint8_t>& image)
    {
        size_t black = 0;
        size_t pixels = image.size() / 4;
        for (size_t pixel = 0; pixel < pixels; pixel++) {
            if (brightness(image, pixel) < 6) {
                black++;
            }
        }
        return static_cast<float>(black) / static_cast<float>(pixels);
    }

    bool animatedTexture(dx::UObject* texture)
    {
        if (!texture) {
            return false;
        }
        dx::objects::ensureLoaded(texture);
        dx::UTexture* tex = dx::cast<dx::UTexture>(texture);
        return dx::texture::AnimNext(texture) != nullptr || (tex && dx::ProceduralTextures::isProcedural(tex));
    }

    std::vector<dx::BspSurf*> surfacesWhere(dx::World& world, bool (*keep)(const dx::BspSurf&))
    {
        std::vector<dx::BspSurf*> found;
        if (!world.level || !world.level->model) {
            return found;
        }
        for (dx::BspSurf& surf : world.level->model->surfs) {
            if (!(surf.polyFlags & invisibleFlag) && keep(surf)) {
                found.push_back(&surf);
            }
        }
        return found;
    }

    std::vector<dx::UObject*> animatedBrushActors(dx::World& world)
    {
        std::vector<dx::UObject*> found;
        for (dx::UObject* a : world.actors) {
            if (!a || a->destroyed || dx::actor::bHidden(a) || dx::actor::DrawType(a) != 3) {
                continue;
            }
            dx::UModel* model = dx::cast<dx::UModel>(dx::actor::Brush(a));
            if (!model) {
                continue;
            }
            for (const dx::BspSurf& surf : model->surfs) {
                if (animatedTexture(surf.texture)) {
                    found.push_back(a);
                    break;
                }
            }
        }
        return found;
    }

    void setInvisible(const std::vector<dx::BspSurf*>& surfaces, bool invisible)
    {
        for (dx::BspSurf* surf : surfaces) {
            if (invisible) {
                surf->polyFlags |= invisibleFlag;
            } else {
                surf->polyFlags &= ~invisibleFlag;
            }
        }
    }

    void addSurfaceViews(std::vector<View>& views, const dx::UModel& model, const dx::Vector& offset, bool (*keep)(const dx::BspSurf&), size_t limit)
    {
        std::vector<int32_t> seen;
        for (const dx::BspNode& node : model.nodes) {
            if (seen.size() >= limit) {
                return;
            }
            if (node.surf < 0 || node.surf >= static_cast<int32_t>(model.surfs.size()) || node.numVertices < 3) {
                continue;
            }
            const dx::BspSurf& surf = model.surfs[node.surf];
            if ((surf.polyFlags & invisibleFlag) || !keep(surf) || std::find(seen.begin(), seen.end(), node.surf) != seen.end()) {
                continue;
            }
            seen.push_back(node.surf);
            dx::Vector center;
            for (int i = 0; i < node.numVertices; i++) {
                center = center + model.points[model.verts[node.vertPool + i].vertex];
            }
            center = center * (1.0f / node.numVertices) + offset;
            dx::Vector normal = model.vectors[surf.vNormal];
            views.push_back({ center + normal * 64.0f, dx::vectorRotation(normal * -1.0f) });
        }
    }

    bool isAnimated(const dx::BspSurf& surf)
    {
        return animatedTexture(surf.texture);
    }

    bool isTranslucent(const dx::BspSurf& surf)
    {
        return (surf.polyFlags & translucentFlag) && !(surf.polyFlags & (modulatedFlag | mirroredFlag));
    }

    std::vector<View> viewsOf(dx::World& world, const std::vector<dx::UObject*>& animatedActors)
    {
        std::vector<View> views;
        for (dx::UObject* a : world.actors) {
            if (!a || a->destroyed || !a->isA(dx::Name("PlayerStart"))) {
                continue;
            }
            dx::Vector eye = dx::actor::Location(a) + dx::Vector { 0, 0, 30 };
            for (int32_t yaw = 0; yaw < 65536; yaw += 16384) {
                views.push_back({ eye, { 0, dx::actor::Rotation(a).yaw + yaw, 0 } });
            }
        }
        addSurfaceViews(views, *world.level->model, {}, isAnimated, 8);
        addSurfaceViews(views, *world.level->model, {}, isTranslucent, 8);
        for (dx::UObject* a : animatedActors) {
            dx::UModel* model = dx::cast<dx::UModel>(dx::actor::Brush(a));
            addSurfaceViews(views, *model, dx::actor::Location(a) - dx::actor::PrePivot(a), isAnimated, 2);
        }
        return views;
    }

    void dump(const std::string& map, size_t view, const char* tag, const std::vector<uint8_t>& image)
    {
        const char* folder = std::getenv("DX_SWEEP_DUMP");
        if (!folder) {
            return;
        }
        std::string path = std::string(folder) + "/" + map + "_" + std::to_string(view) + "_" + tag + ".ppm";
        FILE* f = std::fopen(path.c_str(), "wb");
        if (!f) {
            return;
        }
        std::fprintf(f, "P6 %d %d 255\n", sweepWidth, sweepHeight);
        for (int y = sweepHeight - 1; y >= 0; y--) {
            for (int x = 0; x < sweepWidth; x++) {
                std::fwrite(&image[(y * sweepWidth + x) * 4], 1, 3, f);
            }
        }
        std::fclose(f);
    }
}

TEST_CASE("map sweep flags frozen animated surfaces, darkening see-through surfaces and flickering black areas", "[.sweep]")
{
    SweepContext gl;
    REQUIRE(gl.context != nullptr);
    dx::engine::initialize(DEUSEX_GAME_DATA);
    const char* only = std::getenv("DX_SWEEP_MAPS");
    std::vector<std::string> maps;
    for (const auto& entry : std::filesystem::directory_iterator(std::filesystem::path(DEUSEX_GAME_DATA) / "Maps")) {
        std::string name = entry.path().stem().string();
        if (entry.path().extension() == ".dx" && (!only || std::string(only).find(name) != std::string::npos)) {
            maps.push_back(name);
        }
    }
    std::sort(maps.begin(), maps.end());
    int flagged = 0;
    for (const std::string& map : maps) {
        dx::objects::unloadPackage(dx::Name(map));
        dx::World world;
        if (!world.loadMap(map)) {
            std::printf("SWEEP %s load-failed\n", map.c_str());
            continue;
        }
        dx::SceneRenderer renderer;
        std::vector<dx::BspSurf*> animated = surfacesWhere(world, isAnimated);
        std::vector<dx::UObject*> animatedActors = animatedBrushActors(world);
        std::vector<dx::BspSurf*> translucent = surfacesWhere(world, isTranslucent);
        std::vector<View> views = viewsOf(world, animatedActors);
        for (size_t v = 0; v < views.size(); v++) {
            const View& view = views[v];
            std::vector<uint8_t> base = renderView(renderer, world, view, 1.0);
            std::vector<uint8_t> again = renderView(renderer, world, view, 1.0);
            size_t pixels = base.size() / 4;
            std::vector<bool> unstable(pixels);
            for (size_t pixel = 0; pixel < pixels; pixel++) {
                unstable[pixel] = differs(base, again, pixel);
            }

            setInvisible(animated, true);
            for (dx::UObject* a : animatedActors) {
                dx::actor::bHidden(a) = 1;
            }
            renderer.flushLevel();
            std::vector<uint8_t> withoutAnimated = renderView(renderer, world, view, 1.0);
            setInvisible(animated, false);
            for (dx::UObject* a : animatedActors) {
                dx::actor::bHidden(a) = 0;
            }
            renderer.flushLevel();
            std::vector<size_t> mask;
            for (size_t pixel = 0; pixel < pixels; pixel++) {
                if (differs(base, withoutAnimated, pixel)) {
                    mask.push_back(pixel);
                    unstable[pixel] = true;
                }
            }

            std::vector<dx::UObject*> hiddenActors;
            for (dx::UObject* a : world.actors) {
                if (a && !a->destroyed && !dx::actor::bHidden(a) && dx::actor::DrawType(a) != 3) {
                    dx::actor::bHidden(a) = 1;
                    hiddenActors.push_back(a);
                }
            }
            renderer.flushLevel();
            std::vector<uint8_t> withTranslucent = renderView(renderer, world, view, 1.0);
            renderer.flushLevel();
            std::vector<uint8_t> withTranslucentAgain = renderView(renderer, world, view, 1.0);
            setInvisible(translucent, true);
            renderer.flushLevel();
            std::vector<uint8_t> withoutTranslucent = renderView(renderer, world, view, 1.0);
            setInvisible(translucent, false);
            renderer.flushLevel();
            for (dx::UObject* a : hiddenActors) {
                dx::actor::bHidden(a) = 0;
            }
            size_t darker = 0;
            for (size_t pixel = 0; pixel < pixels; pixel++) {
                if (!unstable[pixel] && !differs(withTranslucent, withTranslucentAgain, pixel) && brightness(withTranslucent, pixel) + 30 < brightness(withoutTranslucent, pixel)) {
                    darker++;
                }
            }

            size_t changed = 0;
            float minBlack = 1.0f;
            float maxBlack = 0.0f;
            for (int step = 0; step <= 10; step++) {
                std::vector<uint8_t> later = renderView(renderer, world, view, 1.0 + step * 0.2);
                for (size_t pixel : mask) {
                    if (std::abs(brightness(base, pixel) - brightness(later, pixel)) > 8) {
                        changed++;
                    }
                }
                size_t black = 0;
                size_t counted = 0;
                for (size_t pixel = 0; pixel < pixels; pixel++) {
                    if (!unstable[pixel]) {
                        counted++;
                        if (brightness(later, pixel) < 6) {
                            black++;
                        }
                    }
                }
                float fraction = counted ? static_cast<float>(black) / static_cast<float>(counted) : 0.0f;
                minBlack = std::min(minBlack, fraction);
                maxBlack = std::max(maxBlack, fraction);
            }

            dump(map, v, "base", base);
            dump(map, v, "noanim", withoutAnimated);
            dump(map, v, "trans", withTranslucent);
            dump(map, v, "notrans", withoutTranslucent);
            if (std::getenv("DX_SWEEP_VERBOSE")) {
                std::printf("SWEEPVIEW %s view %zu eye %.0f %.0f %.0f yaw %d pitch %d mask %zu changed %zu black %.3f-%.3f darker %zu\n", map.c_str(), v, view.eye.x, view.eye.y, view.eye.z, view.rotation.yaw, view.rotation.pitch, mask.size(), changed, minBlack, maxBlack, darker);
            }
            if (mask.size() > 200 && changed * 20 < mask.size()) {
                std::printf("SWEEP %s view %zu frozen-animation pixels %zu changed %zu\n", map.c_str(), v, mask.size(), changed);
                flagged++;
            }
            if (maxBlack - minBlack > 0.08f) {
                std::printf("SWEEP %s view %zu black-flicker min %.3f max %.3f\n", map.c_str(), v, minBlack, maxBlack);
                flagged++;
            }
            if (darker > 300) {
                std::printf("SWEEP %s view %zu translucent-darkens pixels %zu\n", map.c_str(), v, darker);
                flagged++;
            }
        }
        std::printf("SWEEP %s done views %zu animated %zu+%zu translucent %zu\n", map.c_str(), views.size(), animated.size(), animatedActors.size(), translucent.size());
        dx::objects::unloadPackage(dx::Name(map));
    }
    std::printf("SWEEP flagged %d\n", flagged);
}

TEST_CASE("retail comparison spots are written for every map", "[.retailspots]")
{
    const char* out = std::getenv("DX_SPOTS_OUT");
    REQUIRE(out != nullptr);
    dx::engine::initialize(DEUSEX_GAME_DATA);
    const char* only = std::getenv("DX_SWEEP_MAPS");
    std::vector<std::string> maps;
    for (const auto& entry : std::filesystem::directory_iterator(std::filesystem::path(DEUSEX_GAME_DATA) / "Maps")) {
        std::string name = entry.path().stem().string();
        if (entry.path().extension() == ".dx" && (!only || std::string(only).find(name) != std::string::npos)) {
            maps.push_back(name);
        }
    }
    std::sort(maps.begin(), maps.end());
    FILE* f = std::fopen(out, "w");
    REQUIRE(f != nullptr);
    for (const std::string& map : maps) {
        dx::objects::unloadPackage(dx::Name(map));
        dx::World world;
        if (!world.loadMap(map)) {
            continue;
        }
        std::vector<View> views = viewsOf(world, animatedBrushActors(world));
        for (const View& view : views) {
            std::fprintf(f, "%s %.1f %.1f %.1f %d %d\n", map.c_str(), view.eye.x, view.eye.y, view.eye.z, view.rotation.yaw & 65535, view.rotation.pitch & 65535);
        }
        dx::objects::unloadPackage(dx::Name(map));
    }
    std::fclose(f);
}

TEST_CASE("retail comparison spots are rendered by this engine", "[.retailrender]")
{
    const char* spots = std::getenv("DX_SPOTS_IN");
    const char* folder = std::getenv("DX_RENDER_OUT");
    REQUIRE(spots != nullptr);
    REQUIRE(folder != nullptr);
    constexpr int width = 800;
    constexpr int height = 600;
    SDL_SetMainReady();
    REQUIRE(SDL_InitSubSystem(SDL_INIT_VIDEO) == 0);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
    SDL_Window* window = SDL_CreateWindow("retail", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED, width, height, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
    REQUIRE(window != nullptr);
    SDL_GLContext context = SDL_GL_CreateContext(window);
    REQUIRE(context != nullptr);
    REQUIRE(gladLoadGL(reinterpret_cast<GLADloadfunc>(SDL_GL_GetProcAddress)));
    dx::engine::initialize(DEUSEX_GAME_DATA);
    FILE* in = std::fopen(spots, "r");
    REQUIRE(in != nullptr);
    char mapName[128];
    float x = 0;
    float y = 0;
    float z = 0;
    int yaw = 0;
    int pitch = 0;
    std::string loaded;
    std::unique_ptr<dx::World> world;
    std::unique_ptr<dx::SceneRenderer> renderer;
    int index = 0;
    while (std::fscanf(in, "%127s %f %f %f %d %d", mapName, &x, &y, &z, &yaw, &pitch) == 6) {
        if (loaded != mapName) {
            renderer.reset();
            world.reset();
            if (!loaded.empty()) {
                dx::objects::unloadPackage(dx::Name(loaded));
            }
            loaded = mapName;
            index = 0;
            dx::objects::unloadPackage(dx::Name(loaded));
            world = std::make_unique<dx::World>();
            if (!world->loadMap(loaded)) {
                world.reset();
                continue;
            }
            renderer = std::make_unique<dx::SceneRenderer>();
            dx::World* current = world.get();
            renderer->iteratorHook = [current](dx::UObject* actor, const std::function<void(dx::UObject*)>& emit) {
                return dx::deusex::renderIterate(*current, actor, emit);
            };
            int ticks = std::getenv("DX_RENDER_TICKS") ? std::atoi(std::getenv("DX_RENDER_TICKS")) : 0;
            for (int i = 0; i < ticks; i++) {
                world->tick(1.0f / 30.0f);
            }
        }
        if (!world) {
            continue;
        }
        dx::actor::bHidden(world->player()) = 1;
        renderer->setOptions(dx::RenderOptions {});
        renderer->setTime(1.0);
        renderer->beginFrame(width, height);
        renderer->drawScene(world->level, world->actors, { x, y, z }, { pitch, yaw, 0 }, 75.0f, world->player());
        renderer->endFrame();
        if (std::getenv("DX_RENDER_BRIGHTNESS")) {
            renderer->applyBrightness(static_cast<float>(std::atof(std::getenv("DX_RENDER_BRIGHTNESS"))));
        }
        std::vector<uint8_t> rgba;
        int w = 0;
        int h = 0;
        renderer->readPixels(rgba, w, h);
        std::string path = std::string(folder) + "/" + loaded + "_" + std::to_string(index++) + ".ppm";
        FILE* f = std::fopen(path.c_str(), "wb");
        if (f) {
            std::fprintf(f, "P6 %d %d 255\n", w, h);
            for (int row = 0; row < h; row++) {
                for (int col = 0; col < w; col++) {
                    std::fwrite(&rgba[(row * w + col) * 4], 1, 3, f);
                }
            }
            std::fclose(f);
        }
    }
    std::fclose(in);
    renderer.reset();
    world.reset();
    if (!loaded.empty()) {
        dx::objects::unloadPackage(dx::Name(loaded));
    }
    SDL_GL_DeleteContext(context);
    SDL_DestroyWindow(window);
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
}
