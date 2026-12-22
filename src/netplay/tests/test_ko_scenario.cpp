#include "TestHarness.h"

#include "game/KoScenarioPolicy.h"

using namespace qgame;

QNP_TEST(KoScenarioParserNeedsTheExactOptIn) {
    QNP_CHECK(parseKoScenario("live-e2e:partner-body-ko")
              == KoScenario::PartnerBodyKo);
    QNP_CHECK(parseKoScenario("live-e2e:partner-body-ko:control")
              == KoScenario::PartnerBodyKoControl);
    QNP_CHECK(parseKoScenario("live-e2e:partner-body-ko:active")
              == KoScenario::PartnerActiveKo);
    QNP_CHECK(parseKoScenario(nullptr) == KoScenario::None);
    QNP_CHECK(parseKoScenario("") == KoScenario::None);
    QNP_CHECK(parseKoScenario("partner-body-ko") == KoScenario::None);
    QNP_CHECK(parseKoScenario("live-e2e:") == KoScenario::None);
    QNP_CHECK(parseKoScenario("live-e2e:partner-body-ko:")
              == KoScenario::None);
    QNP_CHECK(parseKoScenario("live-e2e:partner-body-kox")
              == KoScenario::None);
}

QNP_TEST(KoScenarioPutsThePartnerBehindTheBodyBeforeTheMotion) {
    KoScenarioView v{};
    v.attackerX = 200;
    v.bodyX = 316;
    v.activeX = 316;
    v.activeReady = true;
    v.attackerReady = true;
    v.activeCharacter = 1;
    KoScenarioAttack attack{};
    const KoScenario body = KoScenario::PartnerBodyKo;
    QNP_CHECK(scenarioDefenderInput(body, v, 0) == qinput::kLogicalD);
    QNP_CHECK(scenarioDefenderInput(body, v, 3) == 0u);
    QNP_CHECK(scenarioAttackerInput(body, v, 0, attack) == 0u);

    v.activeCharacter = kScenarioPartnerCharacter;
    v.form = kScenarioSplitForm;
    QNP_CHECK(scenarioDefenderInput(body, v, 0) == qinput::kLogicalLeft);
    v.activeX = v.bodyX - kScenarioTakeoffGap;
    QNP_CHECK(scenarioDefenderInput(body, v, 0)
              == (qinput::kLogicalUp | qinput::kLogicalRight));
    v.activeAirborne = true;
    QNP_CHECK(scenarioDefenderInput(body, v, 0) == 0u);
    v.activeAirborne = false;
    v.activeX = v.bodyX + kScenarioLandedGap;
    QNP_CHECK(scenarioDefenderInput(body, v, 0) == qinput::kLogicalRight);
    v.activeX = v.bodyX;
    QNP_CHECK(scenarioDefenderInput(KoScenario::PartnerActiveKo, v, 0)
              == qinput::kLogicalLeft);

    v.activeX = v.bodyX + kScenarioBodyGap;
    QNP_CHECK(scenarioDefenderInput(body, v, 0) == 0u);
    QNP_CHECK(scenarioAttackerInput(body, v, 0, attack)
              == qinput::kLogicalRight);
    QNP_CHECK(!attack.running);

    v.attackerX = v.bodyX - kScenarioSpecialRange;
    const auto step = [&](uint32_t frame) {
        return scenarioAttackerInput(body, v, frame, attack);
    };
    QNP_CHECK(step(100) == qinput::kLogicalDown);
    QNP_CHECK(step(103) == (qinput::kLogicalDown | qinput::kLogicalLeft));
    QNP_CHECK(step(106) == (qinput::kLogicalLeft | qinput::kLogicalB));
    QNP_CHECK(step(109) == 0u);
    QNP_CHECK(step(100 + kScenarioSpecialPeriod) == qinput::kLogicalDown);
}
