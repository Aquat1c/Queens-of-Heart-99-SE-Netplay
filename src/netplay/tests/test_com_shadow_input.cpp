#include "TestHarness.h"
#include "PinnedImageBytes.h"
#include "RuntimeExecutableFixtures.h"

#include "netplay/ComShadowInput.h"
#include "qoh99/generated/FunctionCatalog.hpp"

#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

using namespace qnetplay;

namespace {

uint32_t nativeHumanRead(uint32_t raw, uint32_t facing) {
    if (facing == 1u) {
        if ((raw & 0x80000u) != 0u) return (raw & 0xFFF3FFFFu) | 0x40000u;
        if ((raw & 0x40000u) != 0u) return (raw & 0xFFF3FFFFu) | 0x80000u;
    }
    return raw;
}

uint32_t readLogicalVa(bool november) {
    using qoh99::generated_model::FunctionId;
    for (const auto& f : qoh99::generated_model::kFunctions) {
        if (f.id == FunctionId::ReadLogicalInput) {
            return static_cast<uint32_t>(
                november ? f.se2006Va : f.game2000Va);
        }
    }
    return 0u;
}

std::vector<uint8_t> pattern(size_t size, uint8_t seed) {
    std::vector<uint8_t> bytes(size);
    for (size_t i = 0; i < size; ++i)
        bytes[i] = static_cast<uint8_t>(seed + i * 7u);
    return bytes;
}

}

QNP_TEST(ComInputOptInIsExact) {
    char exact[64] = "live-e2e:com-as-player";
    QNP_CHECK(comInputOptInMatches(exact, std::strlen(exact), sizeof(exact)));
    char other[64] = "live-e2e:com-as-player ";
    QNP_CHECK(!comInputOptInMatches(other, std::strlen(other), sizeof(other)));
    char one[64] = "1";
    QNP_CHECK(!comInputOptInMatches(one, 1u, sizeof(one)));
    QNP_CHECK(!comInputOptInMatches(exact, 0u, sizeof(exact)));
    QNP_CHECK(!comInputOptInMatches(exact, sizeof(exact), sizeof(exact)));
    QNP_CHECK(!comInputOptInMatches(nullptr, 4u, 64u));
}

QNP_TEST(ComWordPassesThroughWhenFacingZero) {
    QNP_CHECK(comWordToCaptureMask(0x00080001u, 0u) == 0x00080001u);
    QNP_CHECK(comWordToCaptureMask(0x00060000u, 0u) == 0x00060000u);
    QNP_CHECK(comWordToCaptureMask(0xFFF00000u, 0u) == 0u);
    QNP_CHECK(comWordToCaptureMask(0x00100004u, 2u) == 0x00000004u);
}

QNP_TEST(ComWordMirrorsHorizontalWhenFacingOne) {
    QNP_CHECK(comWordToCaptureMask(0x00080000u, 1u) == 0x00040000u);
    QNP_CHECK(comWordToCaptureMask(0x00040000u, 1u) == 0x00080000u);
    QNP_CHECK(comWordToCaptureMask(0x00090000u, 1u) == 0x00050000u);
    QNP_CHECK(comWordToCaptureMask(0x00060002u, 1u) == 0x000A0002u);
    QNP_CHECK(comWordToCaptureMask(0x00020008u, 1u) == 0x00020008u);
    QNP_CHECK(comWordToCaptureMask(0x000C0000u, 1u) == 0x00040000u);
}

QNP_TEST(ComWordSurvivesTheNativeHumanRead) {
    const uint32_t words[] = {
        0u, 0x1u, 0x4u, 0x10000u, 0x20000u, 0x40000u, 0x80000u,
        0x90000u, 0x60000u, 0x40004u, 0xA0001u, 0x50008u,
    };
    for (const uint32_t word : words) {
        for (uint32_t facing = 0u; facing <= 1u; ++facing) {
            QNP_CHECK(nativeHumanRead(
                          comWordToCaptureMask(word, facing), facing)
                      == word);
        }
    }
}

QNP_TEST(ComDispatcherAddressFollowsTheBuildShift) {
    QNP_CHECK(comDispatcherAddress(0u) == 0u);
    QNP_CHECK(comDispatcherAddress(kComDispatcherBelowReadLogical) == 0u);
    const uintptr_t november = comDispatcherAddress(readLogicalVa(true));
    const uintptr_t december = comDispatcherAddress(readLogicalVa(false));
    QNP_CHECK(november != 0u && december == november + 0x20u);
    QNP_CHECK(readLogicalVa(true) - november
              == kComDispatcherBelowReadLogical);
}

QNP_TEST(ComDispatcherPrologueMatchesBothQualifiedBuilds) {
    test::RuntimeExecutableFixtures paths{};
    std::string error;
    QNP_REQUIRE(test::resolveRuntimeExecutableFixtures(paths, error));
    test::PinnedImageBytes november, december;
    QNP_REQUIRE(november.load(
        paths.novemberExecutable.generic_u8string(), error));
    QNP_REQUIRE(december.load(
        paths.decemberExecutable.generic_u8string(), error));

    std::array<uint8_t, kComDispatcherPrologue.size()> got{};
    QNP_REQUIRE(november.readVa(
        static_cast<uint32_t>(comDispatcherAddress(readLogicalVa(true))),
        got.data(), static_cast<uint32_t>(got.size())));
    QNP_CHECK(got == kComDispatcherPrologue);
    QNP_REQUIRE(december.readVa(
        static_cast<uint32_t>(comDispatcherAddress(readLogicalVa(false))),
        got.data(), static_cast<uint32_t>(got.size())));
    QNP_CHECK(got == kComDispatcherPrologue);
    QNP_REQUIRE(december.readVa(
        static_cast<uint32_t>(comDispatcherAddress(readLogicalVa(true))),
        got.data(), static_cast<uint32_t>(got.size())));
    QNP_CHECK(got != kComDispatcherPrologue);
}

QNP_TEST(ComNativeConstantsMatchBothQualifiedBuilds) {
    test::RuntimeExecutableFixtures paths{};
    std::string error;
    QNP_REQUIRE(test::resolveRuntimeExecutableFixtures(paths, error));
    const std::filesystem::path* images[] = {
        &paths.novemberExecutable, &paths.decemberExecutable,
    };
    for (const std::filesystem::path* path : images) {
        test::PinnedImageBytes image;
        QNP_REQUIRE(image.load(path->generic_u8string(), error));
        uint8_t title[5] = {};
        QNP_REQUIRE(image.readVa(0x45BE30u, title, sizeof(title)));
        uint32_t handle = 0;
        std::memcpy(&handle, title + 1, sizeof(handle));
        QNP_CHECK(title[0] == 0xA1u);
        QNP_CHECK(handle == kComWindowHandleAddr);

        uint8_t select[20] = {};
        QNP_REQUIRE(image.readVa(0x4614D0u, select, sizeof(select)));
        uint32_t headers = 0;
        std::memcpy(&headers, select + 16, sizeof(headers));
        QNP_CHECK(select[14] == 0x8Du && select[15] == 0xB8u);
        QNP_CHECK(headers == kComScriptBankHeadersAddr);

        uint8_t brain[48] = {};
        QNP_REQUIRE(image.readVa(0x44CFF0u, brain, sizeof(brain)));
        uint32_t queue = 0;
        std::memcpy(&queue, brain + 40, sizeof(queue));
        QNP_CHECK(brain[37] == 0x8Du && brain[38] == 0x34u
                  && brain[39] == 0x95u);
        QNP_CHECK(queue == kComQueueBase);
    }
}

QNP_TEST(ComShadowRangesAreDisjointAndCarryOnlyComState) {
    for (uint32_t slot = 0u; slot < 2u; ++slot) {
        const auto specs = comShadowRangeSpecs(slot);
        QNP_CHECK(specs[0].address == kComQueueBase + 436u * slot);
        QNP_CHECK(specs[0].carried && specs[1].carried
                  && specs[2].carried && specs[3].carried);
        QNP_CHECK(specs[kComShadowRngRangeIndex].address
                  == kComRngSeedsAddr);
        for (size_t i = 4u; i < specs.size(); ++i)
            QNP_CHECK(!specs[i].carried);
        QNP_CHECK(specs.back().address == kComWindowHandleAddr);
        for (size_t a = 0u; a < specs.size(); ++a) {
            QNP_CHECK(specs[a].size != 0u);
            for (size_t b = a + 1u; b < specs.size(); ++b) {
                QNP_CHECK(
                    specs[a].address + specs[a].size <= specs[b].address
                    || specs[b].address + specs[b].size
                        <= specs[a].address);
            }
        }
    }
    QNP_CHECK(kComScriptVmAddr + kComScriptVmSize == 0x66EBA4u);
}

QNP_TEST(ComShadowSwapLeavesSimulationBytesUntouched) {
    std::vector<uint8_t> queue = pattern(436u, 3u);
    std::vector<uint8_t> rng = pattern(8u, 90u);
    std::vector<uint8_t> scratch = pattern(16u, 200u);
    const std::vector<uint8_t> simQueue = queue;
    const std::vector<uint8_t> simRng = rng;
    const std::vector<uint8_t> simScratch = scratch;

    ComShadowSwap swap;
    QNP_CHECK(!swap.enter());
    QNP_REQUIRE(swap.add(queue.data(), queue.size(), true));
    QNP_REQUIRE(swap.add(rng.data(), rng.size(), true));
    QNP_REQUIRE(swap.add(scratch.data(), scratch.size(), false));
    QNP_CHECK(!swap.enter());
    QNP_REQUIRE(swap.seedPrivateFromLive());
    const uint8_t privateSeed[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
    QNP_REQUIRE(swap.setPrivate(1u, privateSeed, sizeof(privateSeed)));
    QNP_CHECK(!swap.setPrivate(2u, privateSeed, sizeof(privateSeed)));
    QNP_CHECK(!swap.setPrivate(1u, privateSeed, 4u));

    for (uint8_t round = 0u; round < 3u; ++round) {
        QNP_REQUIRE(swap.enter());
        QNP_CHECK(swap.entered());
        QNP_CHECK(!swap.enter());
        QNP_CHECK(scratch == simScratch);
        if (round == 0u) {
            QNP_CHECK(queue == simQueue);
            QNP_CHECK(std::memcmp(rng.data(), privateSeed, 8u) == 0);
        } else {
            QNP_CHECK(queue[5] == static_cast<uint8_t>(simQueue[5] + round));
            QNP_CHECK(rng[0] == static_cast<uint8_t>(1u + round));
        }
        ++queue[5];
        ++rng[0];
        scratch[2] = 0xEEu;
        QNP_REQUIRE(swap.leave(true));
        QNP_CHECK(!swap.leave(true));
        QNP_CHECK(queue == simQueue);
        QNP_CHECK(rng == simRng);
        QNP_CHECK(scratch == simScratch);
    }
    QNP_CHECK(swap.privateBytes(0u)[5]
              == static_cast<uint8_t>(simQueue[5] + 3u));
    QNP_CHECK(swap.privateBytes(2u) == nullptr);
}

QNP_TEST(ComShadowSwapDropsPrivateProgressOfAFailedCall) {
    std::vector<uint8_t> queue = pattern(32u, 9u);
    const std::vector<uint8_t> sim = queue;
    ComShadowSwap swap;
    QNP_REQUIRE(swap.add(queue.data(), queue.size(), true));
    QNP_REQUIRE(swap.seedPrivateFromLive());
    QNP_REQUIRE(swap.enter());
    queue[0] = 0x77u;
    QNP_REQUIRE(swap.leave(false));
    QNP_CHECK(queue == sim);
    QNP_CHECK(swap.privateBytes(0u)[0] == sim[0]);
}

QNP_TEST(ComShadowSwapFollowsTheSimulationBetweenCalls) {
    std::vector<uint8_t> queue = pattern(32u, 9u);
    ComShadowSwap swap;
    QNP_REQUIRE(swap.add(queue.data(), queue.size(), true));
    QNP_REQUIRE(swap.seedPrivateFromLive());
    QNP_REQUIRE(swap.enter());
    queue[1] = 0x11u;
    QNP_REQUIRE(swap.leave(true));
    queue[2] = 0x22u;
    const std::vector<uint8_t> rolledBack = queue;
    QNP_REQUIRE(swap.enter());
    QNP_CHECK(queue[1] == 0x11u);
    QNP_CHECK(queue[2] != 0x22u);
    QNP_REQUIRE(swap.leave(true));
    QNP_CHECK(queue == rolledBack);
}

QNP_TEST(ComShadowSwapRejectsOverlapAndLateRanges) {
    std::vector<uint8_t> bytes(64u, 0u);
    ComShadowSwap swap;
    QNP_REQUIRE(swap.add(bytes.data(), 32u, true));
    QNP_CHECK(!swap.add(bytes.data() + 16u, 32u, false));
    QNP_CHECK(!swap.add(nullptr, 4u, false));
    QNP_CHECK(!swap.add(bytes.data() + 32u, 0u, false));
    QNP_REQUIRE(swap.add(bytes.data() + 32u, 32u, false));
    QNP_CHECK(!swap.seeded());
    QNP_REQUIRE(swap.seedPrivateFromLive());
    QNP_REQUIRE(swap.enter());
    QNP_CHECK(!swap.add(bytes.data() + 48u, 4u, false));
    QNP_CHECK(!swap.seedPrivateFromLive());
    QNP_REQUIRE(swap.leave(true));
    swap.clear();
    QNP_CHECK(swap.rangeCount() == 0u && !swap.seeded());
}

QNP_TEST(ComShadowHealthDisablesAfterRepeatedLeaksOrOneFault) {
    ComShadowHealth health;
    health.recordCall();
    health.recordLeak();
    health.recordLeak();
    QNP_CHECK(!health.disabled);
    health.recordLeak();
    QNP_CHECK(health.disabled && health.leaks == kComShadowIssueLimit);
    ComShadowHealth fault;
    fault.recordFault();
    QNP_CHECK(fault.disabled && fault.faults == 1u);
}

namespace {

uint32_t nativeCharselectMove(uint32_t cursor, uint32_t mask) {
    if (mask == kComWordLeft) {
        if (cursor % 8u == 0u) cursor = 8u * (cursor / 8u) + 8u;
        return cursor - 1u;
    }
    if (mask == kComWordRight) {
        if (cursor % 8u == 7u) return 8u * (cursor / 8u);
        return cursor + 1u;
    }
    if (mask == kComWordUp) {
        if (cursor < 8u) cursor += 24u;
        return (cursor - 8u) % 24u;
    }
    if (mask == kComWordDown) return (cursor + 8u) % 24u;
    return cursor;
}

}

QNP_TEST(ComCharselectWalkReachesEveryCellWithSingleDirections) {
    for (uint32_t start = 0u; start < kComCharselectCells; ++start) {
        for (uint32_t target = 0u; target < kComCharselectCells; ++target) {
            uint32_t cursor = start;
            uint32_t steps = 0u;
            for (; cursor != target && steps < 8u; ++steps) {
                const uint32_t mask =
                    comCharselectMask(true, cursor, target, false);
                QNP_CHECK(mask == kComWordLeft || mask == kComWordRight
                          || mask == kComWordUp || mask == kComWordDown);
                cursor = nativeCharselectMove(cursor, mask);
            }
            QNP_CHECK(cursor == target);
            QNP_CHECK(steps <= 5u);
            QNP_CHECK(comCharselectMask(true, cursor, target, false)
                      == kComCharselectConfirm);
            QNP_CHECK(comCharselectMask(true, cursor, target, true)
                      == (kComCharselectConfirm | kComCharselectAlternate));
        }
    }
}

QNP_TEST(ComCharselectConfirmsOnceBrowsingIsOver) {
    QNP_CHECK(comCharselectMask(false, 3u, 20u, true)
              == kComCharselectConfirm);
    QNP_CHECK(comCharselectMask(true, 24u, 2u, false)
              == kComCharselectConfirm);
    QNP_CHECK(comCharselectMask(true, 2u, 99u, false)
              == kComCharselectConfirm);
}

QNP_TEST(ComCharselectTargetAdvancesOnEveryRematchVisit) {
    QNP_CHECK(comCharselectTarget(5u, 0u) == 5u);
    QNP_CHECK(comCharselectTarget(5u, 1u) == 5u);
    QNP_CHECK(comCharselectTarget(5u, 2u) == 6u);
    QNP_CHECK(comCharselectTarget(23u, 2u) == 0u);
    QNP_CHECK(comCharselectTarget(22u, 4u) == 1u);
}

QNP_TEST(ComShadowSwapKeepsScriptErrorPatchesPrivate) {
    constexpr size_t kPatchOffsets[] = { 0x7A08u, 0x67C6u };
    std::vector<uint8_t> bank = pattern(0x8000u, 17u);
    for (const size_t offset : kPatchOffsets) {
        bank[offset] = 0x2Fu;
        bank[offset + 1u] = 0x00u;
    }
    const std::vector<uint8_t> simBank = bank;
    QNP_REQUIRE(comScriptBankCarryable(0x1000000u, bank.size()));

    ComShadowSwap swap;
    QNP_REQUIRE(swap.add(bank.data(), bank.size(), true));
    QNP_REQUIRE(swap.seedPrivateFromLive());
    for (const size_t offset : kPatchOffsets) {
        QNP_REQUIRE(swap.enter());
        QNP_CHECK(bank[offset] == 0x2Fu);
        const uint16_t stop = 106u;
        std::memcpy(bank.data() + offset, &stop, sizeof(stop));
        QNP_REQUIRE(swap.leave(true));
        QNP_CHECK(bank == simBank);
    }
    QNP_REQUIRE(swap.enter());
    for (const size_t offset : kPatchOffsets) {
        QNP_CHECK(bank[offset] == 0x6Au && bank[offset + 1u] == 0u);
    }
    size_t differing = 0u;
    for (size_t i = 0u; i < bank.size(); ++i)
        if (bank[i] != simBank[i]) ++differing;
    QNP_CHECK(differing == 2u);
    QNP_REQUIRE(swap.leave(true));
    QNP_CHECK(bank == simBank);
}

QNP_TEST(ComScriptBankMustBeARealRange) {
    QNP_CHECK(!comScriptBankCarryable(0u, 0x100u));
    QNP_CHECK(!comScriptBankCarryable(0x1000000u, 0u));
    QNP_CHECK(!comScriptBankCarryable(0x1000000u, 1u));
    QNP_CHECK(!comScriptBankCarryable(
        0x1000000u, kComScriptBankMaxBytes + 1u));
    QNP_CHECK(comScriptBankCarryable(0x1000000u, 0x7A0Au));
}

QNP_TEST(ComShadowKeyIgnoresTheActiveFighterAddress) {
    ComShadowKey key{};
    key.epoch = 1u;
    key.layout = 1u;
    key.slot = 1u;
    key.bankPointer = 0x1000000u;
    key.bankBytes = 0x8000u;
    ComShadowKey same = key;
    QNP_CHECK(key == same);
    ComShadowKey other = key;
    other.epoch = 2u;
    QNP_CHECK(!(key == other));
    other = key;
    other.layout = 2u;
    QNP_CHECK(!(key == other));
    other = key;
    other.bankPointer += 4u;
    QNP_CHECK(!(key == other));
    other = key;
    other.bankBytes += 2u;
    QNP_CHECK(!(key == other));
}
