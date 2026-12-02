#include "stdafx.h"
#include "MCTest.h"
#include "object/MCObjectType.h"
#include "object/MCObjectTypeManager.h"
#include "TestGame.h"
#include "lib/MCPacketFile.h"
#include "main/MCGamePaths.h"

// ObjectTypeManager's teardown: the original dropped its type and object heaps whole, freeing the types still
// loaded (kept ones and ones still counted as used) without their destructors. The port deletes those types, and its
// block stores go with it.

namespace
{
    /// <summary>An object type that records its destruction.</summary>
    class TrackedType : public MCObjectType
    {
    public:
        explicit TrackedType(bool& destroyedFlag) : destroyed(destroyedFlag) {}
        ~TrackedType() override { destroyed = true; }

        bool& destroyed;
    };
}

TEST_CASE("object types: the manager deletes the types still loaded when it goes")
{
    auto manager = std::make_unique<MCObjectTypeManager>();
    bool keptDestroyed = false;
    bool usedDestroyed = false;
    // The test refers to the types (the manager owns them, so it alone decides when they go).
    const std::weak_ptr<MCObjectType> kept = manager->Add(std::make_shared<TrackedType>(keptDestroyed));
    kept.lock()->ObjTypeNum = 11;
    kept.lock()->KeepMe = 1;
    const std::weak_ptr<MCObjectType> used = manager->Add(std::make_shared<TrackedType>(usedDestroyed));
    used.lock()->ObjTypeNum = 12;
    used.lock()->NumUsers = 2;
    CHECK(manager->Find(11) == kept.lock());
    CHECK(manager->Find(12) == used.lock());

    // Releasing one user of a used type keeps it loaded.
    manager->Remove(*used.lock());
    CHECK(!usedDestroyed);
    CHECK_EQ(used.lock()->NumUsers, 1);
    CHECK(manager->Find(12) == used.lock());

    // Releasing the last user of a kept type keeps it too.
    manager->Remove(*kept.lock());
    CHECK(!keptDestroyed);
    CHECK(manager->Find(11) == kept.lock());

    manager->TypeData.Allocate(64);
    manager->ObjectData.Allocate(32);
    CHECK_EQ(manager->TypeData.Count(), 1u);
    CHECK_EQ(manager->ObjectData.Count(), 1u);
    manager.reset();
    CHECK(keptDestroyed);
    CHECK(usedDestroyed);
}

TEST_CASE("object types: a type nobody uses is deleted when its last user goes")
{
    MCObjectTypeManager manager;
    bool destroyed = false;
    const std::weak_ptr<MCObjectType> type = manager.Add(std::make_shared<TrackedType>(destroyed));
    type.lock()->ObjTypeNum = 20;
    type.lock()->NumUsers = 1;
    manager.Remove(*type.lock());
    CHECK(destroyed);
    CHECK(manager.Find(20) == nullptr);
}

// Diagnostic (2026-11-17): the game's own strike records, to tell the player's airstrikes (types 0-2, objects 249, 248
// and 250) from the Clan's (types 4-6, objects 508, 507 and 509). Prints each record's text; no checks of its own.
TEST_CASE("game: print the airstrike object records of object2.pak")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    MCTestGame::OpenFastFiles();
    MCPacketFile objects;
    REQUIRE_EQ(objects.Open(GamePath(ObjectPath, "object2", ".pak")), 0);

    for (const int32_t type : {249, 248, 250, 508, 507, 509})
    {
        if (objects.SeekPacket(type) != 0)
        {
            std::cout << "  object " << type << ": no packet\n";
            continue;
        }

        std::vector<uint8_t> bytes(static_cast<size_t>(objects.GetPacketSize()));
        objects.Read(bytes);
        std::cout << "  ===== object " << type << " (" << bytes.size() << " bytes)\n"
                  << std::string(bytes.begin(), bytes.end()) << "\n";
    }
}
