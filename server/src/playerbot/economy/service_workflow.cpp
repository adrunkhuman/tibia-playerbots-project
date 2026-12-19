#include "otpch.h"

#include "playerbot/economy/service_workflow.h"

namespace playerbot {

namespace {
	constexpr uint32_t npcReplyDelay = 1000;
	constexpr uint32_t maximumShopTransactionAmount = 100;
}

void PlayerBotServiceWorkflow::reset(PlayerBotServiceIntent intent)
{
	npcSession.reset();
	serviceSession.reset();
	serviceStage = PlayerBotServiceStage::Discover;
	serviceIntent = intent;
	shopProviders.clear();
	bankProviders.clear();
	pendingSlottedItem = 0;
	pendingSlottedSlot = CONST_SLOT_WHEREEVER;
	pendingSlottedBackpackItems = 0;
	slottedMoveAttempts = 0;
	shopOpenAttempts = 0;
	unavailableSlottedSales.clear();
	providerApproach.reset();
	pendingApproachRoute.reset();
	unavailableProviderIds.clear();
	providerRouteCosts.clear();
	providersRequiringNpcTravel.clear();
	liquidationPlan.reset();
	survivalRestock = false;
	bankingForSpace = false;
}

PlayerBotServiceCommand PlayerBotServiceWorkflow::retirePreparationPurchase(const PlayerBotServiceObservation& observation)
{
	if (serviceIntent != PlayerBotServiceIntent::PreparationPurchase) return {};
	PlayerBotServiceCommand result;
	if (serviceSession.hasShopTransaction()) {
		auto finalObservation = observation;
		finalObservation.maximumAttempts = 1;
		result = verifyShop(finalObservation, true);
	}
	reset();
	return result;
}

bool PlayerBotServiceWorkflow::reportNpcReply(uint32_t playerId, uint32_t replyingPlayerId, uint32_t npcId, uint8_t type)
{
	return npcSession.acceptReply(playerId, replyingPlayerId, npcId, type);
}

std::optional<Position> PlayerBotServiceWorkflow::rejectSelectedApproach()
{
	const std::optional<Position> rejected = providerApproach.selected();
	if (!rejected) return std::nullopt;
	providerApproach.reject(*rejected, "route_unavailable");
	pendingApproachRoute.reset();
	return rejected;
}

bool PlayerBotServiceWorkflow::rejectIncompleteApproach(const Position& tile)
{
	if (!providerApproach.hasAlternative(tile)) return false;
	providerApproach.reject(tile, "route_incomplete");
	if (pendingApproachRoute == tile) pendingApproachRoute.reset();
	return true;
}

PlayerBotServiceProviderWait PlayerBotServiceWorkflow::awaitProviderAtApproach(bool alternativeInRange)
{
	// A provider wanders every few seconds within its spawn radius. Move to a
	// reachable tile in range when one exists; otherwise the provider stands
	// out of reach of every such tile, so wait for it to wander back.
	switch (providerApproach.providerOutOfRange(alternativeInRange)) {
		case PlayerBotApproachVerdict::Wait: return PlayerBotServiceProviderWait::Wait;
		case PlayerBotApproachVerdict::Release:
			pendingApproachRoute.reset();
			return PlayerBotServiceProviderWait::Released;
		default:
			pendingApproachRoute.reset();
			return PlayerBotServiceProviderWait::Rejected;
	}
}

void PlayerBotServiceWorkflow::observeProviders(std::vector<PlayerBotEconomyProvider> shops,
	std::vector<PlayerBotEconomyProvider> bankers)
{
	shopProviders = std::move(shops);
	bankProviders = std::move(bankers);
	std::sort(shopProviders.begin(), shopProviders.end(), [](const auto& left, const auto& right) { return left.id < right.id; });
	std::sort(bankProviders.begin(), bankProviders.end(), [](const auto& left, const auto& right) { return left.id < right.id; });
}

const PlayerBotEconomyProvider* PlayerBotServiceWorkflow::provider(uint32_t id, bool shop) const
{
	const auto& providers = shop ? shopProviders : bankProviders;
	auto it = std::find_if(providers.begin(), providers.end(), [id](const auto& candidate) { return candidate.id == id; });
	return it == providers.end() ? nullptr : &*it;
}

const PlayerBotEconomyProvider* PlayerBotServiceWorkflow::nearestBanker(const Position& position) const
{
	const PlayerBotEconomyProvider* selected = nullptr;
	for (const PlayerBotEconomyProvider& banker : bankProviders) {
		if (unavailableProviderIds.find(banker.id) != unavailableProviderIds.end()) continue;
		if (!selected) {
			selected = &banker;
			continue;
		}
		const auto& left = banker;
		const auto& right = *selected;
		const bool leftCongested = congestedProviderIds.count(left.id) != 0;
		if (leftCongested != (congestedProviderIds.count(right.id) != 0)) {
			if (!leftCongested) selected = &banker;
			continue;
		}
		const uint32_t leftDistance = std::max(Position::getDistanceX(position, left.position), Position::getDistanceY(position, left.position)) +
		                              (position.z == left.position.z ? 0 : 32 * Position::getDistanceZ(position, left.position));
		const uint32_t rightDistance = std::max(Position::getDistanceX(position, right.position), Position::getDistanceY(position, right.position)) +
		                               (position.z == right.position.z ? 0 : 32 * Position::getDistanceZ(position, right.position));
		if (leftDistance < rightDistance) selected = &banker;
	}
	return selected;
}

const PlayerBotEconomyProvider* PlayerBotServiceWorkflow::offerProvider(uint16_t itemId, bool purchase, const Position& position,
	const PlayerBotEconomyCatalog& catalog) const
{
	std::vector<PlayerBotEconomyProvider> available, uncongested;
	for (const PlayerBotEconomyProvider& provider : shopProviders) {
		if (unavailableProviderIds.find(provider.id) != unavailableProviderIds.end()) continue;
		available.push_back(provider);
		if (!congestedProviderIds.count(provider.id)) uncongested.push_back(provider);
	}
	const PlayerBotEconomyProvider* selected = catalog.rankedProvider(uncongested, itemId, purchase, position);
	if (!selected) selected = catalog.rankedProvider(available, itemId, purchase, position);
	if (!selected) return nullptr;
	const auto original = std::find_if(shopProviders.begin(), shopProviders.end(), [selected](const auto& provider) {
		return provider.id == selected->id;
	});
	return original == shopProviders.end() ? nullptr : &*original;
}

void PlayerBotServiceWorkflow::targetProvider(uint32_t id)
{
	if (!npcSession.targets(id)) {
		npcSession.reset(id);
		serviceSession.reset();
		shopOpenAttempts = 0;
		providerApproach.reset();
		pendingApproachRoute.reset();
	}
}

PlayerBotServiceCommand PlayerBotServiceWorkflow::rejectCurrentProvider()
{
	const uint32_t providerId = npcSession.targetId();
	unavailableProviderIds.insert(providerId);
	npcSession.reset();
	providerApproach.reset();
	pendingApproachRoute.reset();
	PlayerBotServiceCommand command{PlayerBotServiceCommandType::Wait, PlayerBotServiceOutcome::Retry, providerId};
	command.cooldownMs = npcReplyDelay;
	return command;
}

PlayerBotServiceCommand PlayerBotServiceWorkflow::approachProvider(const PlayerBotServiceObservation& observation,
	const PlayerBotServiceProviderObservation& provider)
{
	if (provider.inRange) {
		providerRouteCosts[npcSession.targetId()] = 0;
		providersRequiringNpcTravel.erase(npcSession.targetId());
		pendingApproachRoute.reset();
		providerApproach.release();
		providerApproach.providerInRange();
		return {};
	}
	if (npcSession.step() != PlayerBotNpcConversationStep::Greet) {
		npcSession.reset(npcSession.targetId());
		shopOpenAttempts = 0;
	}
	if (const auto& selected = providerApproach.selected()) {
		PlayerBotServiceCommand command{PlayerBotServiceCommandType::NavigateProvider, PlayerBotServiceOutcome::Pending,
		                                npcSession.targetId()};
		command.destination = *selected;
		return command;
	}
	if (!pendingApproachRoute) {
		// Choose from tiles around the provider's live position. It wanders, so
		// tiles ranked around an earlier position may now be out of range.
		if (!provider.approachesObserved) {
			return {PlayerBotServiceCommandType::Wait, PlayerBotServiceOutcome::Pending};
		}
		const Position* preferred =
		    liquidationPlan && liquidationPlan->providerId == npcSession.targetId() &&
		    liquidationPlan->preferredApproach ? &*liquidationPlan->preferredApproach : nullptr;
		std::vector<PlayerBotApproachTile> tiles;
		uint32_t rank = 1;
		for (const auto& approach : provider.approaches) {
			const uint32_t cost = preferred && approach.position == *preferred ? 0 : rank++;
			tiles.push_back({approach.position, cost, approach.occupied});
		}
		providerApproach.offer(std::move(tiles));
	}
	if (pendingApproachRoute) {
		if (observation.approachRoute.providerId != npcSession.targetId() ||
		    observation.approachRoute.destination != *pendingApproachRoute ||
		    observation.approachRoute.result == PlayerBotServiceRouteResult::NotObserved) {
			PlayerBotServiceCommand command{PlayerBotServiceCommandType::ValidateProviderRoute, PlayerBotServiceOutcome::Pending,
			                                npcSession.targetId()};
			command.destination = *pendingApproachRoute;
			return command;
		}
		if (observation.approachRoute.result == PlayerBotServiceRouteResult::Reached) {
			if (liquidationPlan && ((!liquidationPlan->allowNpcTravel && observation.approachRoute.requiresNpcTravel) ||
			    (liquidationPlan->maximumRouteSteps != 0 && observation.approachRoute.steps > liquidationPlan->maximumRouteSteps) ||
			    observation.approachRoute.fare > liquidationPlan->maximumFare)) {
				return rejectCurrentProvider();
			}
			providerRouteCosts[npcSession.targetId()] = observation.approachRoute.steps;
			if (observation.approachRoute.requiresNpcTravel) {
				providersRequiringNpcTravel.insert(npcSession.targetId());
			} else {
				providersRequiringNpcTravel.erase(npcSession.targetId());
			}
			providerApproach.select(*pendingApproachRoute);
			pendingApproachRoute.reset();
			return {PlayerBotServiceCommandType::Wait, PlayerBotServiceOutcome::Success};
		}
		providerApproach.reject(*pendingApproachRoute, "route_unavailable");
		pendingApproachRoute.reset();
	}
	if (const std::optional<Position> candidate = providerApproach.next()) {
		pendingApproachRoute = *candidate;
		PlayerBotServiceCommand command{PlayerBotServiceCommandType::ValidateProviderRoute, PlayerBotServiceOutcome::Pending,
		                                npcSession.targetId()};
		command.destination = *candidate;
		return command;
	}
	return rejectCurrentProvider();
}

PlayerBotServiceCommand PlayerBotServiceWorkflow::establishNpc(const PlayerBotServiceObservation& observation, bool shop)
{
	const auto state = observation.providers.find(npcSession.targetId());
	if (state == observation.providers.end() || !state->second.available) {
		return rejectCurrentProvider();
	}
	if (PlayerBotServiceCommand approach = approachProvider(observation, state->second); approach.type != PlayerBotServiceCommandType::None) {
		return approach;
	}
	if (shop && state->second.shopOpen) {
		shopOpenAttempts = 0;
		npcSession.setStep(PlayerBotNpcConversationStep::Ready);
		npcSession.resetRetries();
		return {PlayerBotServiceCommandType::None};
	}
	if (npcSession.step() == PlayerBotNpcConversationStep::Greet) {
		npcSession.setStep(PlayerBotNpcConversationStep::Request);
		return {PlayerBotServiceCommandType::Speak, PlayerBotServiceOutcome::Pending, npcSession.targetId(), 0, 0,
		        CONST_SLOT_WHEREEVER, "hi"};
	}
	if (npcSession.step() == PlayerBotNpcConversationStep::Request) {
		if (!npcSession.isGreetingAcknowledged()) {
			if (npcSession.retryLimitReached(observation.maximumAttempts)) {
				serviceStage = PlayerBotServiceStage::Failed;
				return {PlayerBotServiceCommandType::Fail, PlayerBotServiceOutcome::Rejected};
			}
			npcSession.setStep(PlayerBotNpcConversationStep::Greet);
			PlayerBotServiceCommand command{PlayerBotServiceCommandType::Wait, PlayerBotServiceOutcome::Retry};
			command.cooldownMs = npcReplyDelay;
			return command;
		}
		npcSession.resetRetries();
		npcSession.setStep(shop ? PlayerBotNpcConversationStep::Confirm : PlayerBotNpcConversationStep::Ready);
		if (!shop) return {PlayerBotServiceCommandType::Wait};
		return {PlayerBotServiceCommandType::Speak, PlayerBotServiceOutcome::Pending, npcSession.targetId(), 0, 0,
		        CONST_SLOT_WHEREEVER, "trade"};
	}
	if (shop && npcSession.step() == PlayerBotNpcConversationStep::Confirm) {
		if (!state->second.shopOpen) {
			if (++shopOpenAttempts >= observation.maximumAttempts) {
				serviceStage = PlayerBotServiceStage::Failed;
				return {PlayerBotServiceCommandType::Fail, PlayerBotServiceOutcome::Rejected};
			}
			npcSession.resetGreetingAcknowledgement();
			npcSession.setStep(PlayerBotNpcConversationStep::Greet);
			PlayerBotServiceCommand command{PlayerBotServiceCommandType::Wait, PlayerBotServiceOutcome::Retry};
			command.cooldownMs = npcReplyDelay;
			return command;
		}
		shopOpenAttempts = 0;
		npcSession.setStep(PlayerBotNpcConversationStep::Ready);
		npcSession.resetRetries();
	}
	return {PlayerBotServiceCommandType::None};
}

bool PlayerBotServiceWorkflow::hasSlottedItem(const PlayerBotServiceObservation& observation, uint16_t itemId, slots_t slot) const
{
	return std::any_of(observation.slottedSaleItems.begin(), observation.slottedSaleItems.end(), [itemId, slot](const auto& item) {
		return item.itemId == itemId && item.slot == slot && item.count != 0;
	});
}

PlayerBotServiceCommand PlayerBotServiceWorkflow::advanceSlottedSale(const PlayerBotServiceObservation& observation, uint16_t itemId)
{
	if (pendingSlottedItem != 0) {
		const uint32_t backpack = observation.backpackSaleCounts.count(pendingSlottedItem) ? observation.backpackSaleCounts.at(pendingSlottedItem) : 0;
		const bool moved = !hasSlottedItem(observation, pendingSlottedItem, pendingSlottedSlot) && backpack > pendingSlottedBackpackItems;
		if (moved) {
			PlayerBotServiceCommand command{PlayerBotServiceCommandType::Wait, PlayerBotServiceOutcome::Success};
			command.itemId = pendingSlottedItem;
			command.sourceSlot = pendingSlottedSlot;
			command.providerAvailable = true;
			pendingSlottedItem = 0;
			pendingSlottedSlot = CONST_SLOT_WHEREEVER;
			slottedMoveAttempts = 0;
			return command;
		}
		if (slottedMoveAttempts >= observation.maximumAttempts) {
			PlayerBotServiceCommand command{PlayerBotServiceCommandType::Wait, PlayerBotServiceOutcome::Unavailable};
			command.itemId = pendingSlottedItem;
			command.sourceSlot = pendingSlottedSlot;
			command.cooldownMs = observation.slottedSaleCooldownMs;
			command.providerAvailable = true;
			unavailableSlottedSales[{pendingSlottedItem, pendingSlottedSlot}] = observation.now +
			    std::chrono::milliseconds(observation.slottedSaleCooldownMs);
			pendingSlottedItem = 0;
			pendingSlottedSlot = CONST_SLOT_WHEREEVER;
			slottedMoveAttempts = 0;
			serviceStage = PlayerBotServiceStage::BuySupplies;
			return command;
		}
	}
	for (const auto& item : observation.slottedSaleItems) {
		if (item.itemId != itemId || item.count == 0) continue;
		auto unavailable = unavailableSlottedSales.find({item.itemId, item.slot});
		if (unavailable != unavailableSlottedSales.end() && unavailable->second > observation.now) continue;
		if (!observation.backpackAvailable) {
			serviceStage = PlayerBotServiceStage::Failed;
			return {PlayerBotServiceCommandType::Fail, PlayerBotServiceOutcome::Unavailable};
		}
		if (!observation.actionAvailable) return {PlayerBotServiceCommandType::Wait, PlayerBotServiceOutcome::Pending};
		if (!observation.backpackOpen) return {PlayerBotServiceCommandType::OpenBackpack, PlayerBotServiceOutcome::Pending};
		pendingSlottedItem = item.itemId;
		pendingSlottedSlot = item.slot;
		pendingSlottedBackpackItems = observation.backpackSaleCounts.count(itemId) ? observation.backpackSaleCounts.at(itemId) : 0;
		++slottedMoveAttempts;
		PlayerBotServiceCommand command{PlayerBotServiceCommandType::MoveSlottedSale, PlayerBotServiceOutcome::Pending, 0,
		                                item.itemId, item.count, item.slot};
		command.attempt = slottedMoveAttempts;
		command.providerAvailable = true;
		return command;
	}
	return {PlayerBotServiceCommandType::Wait, PlayerBotServiceOutcome::Unavailable};
}

PlayerBotServiceCommand PlayerBotServiceWorkflow::verifyShop(const PlayerBotServiceObservation& observation, bool purchase)
{
	const PlayerBotServiceTransaction* transaction = serviceSession.shopTransaction();
	if (!transaction) return {PlayerBotServiceCommandType::None};
	const uint32_t count = observation.inventoryCounts.count(transaction->itemId) ? observation.inventoryCounts.at(transaction->itemId) : 0;
	const PlayerBotServiceVerification result = serviceSession.verifyShopTransaction(count, observation.money, observation.bankBalance,
		purchase, observation.maximumAttempts);
	if (result.result == PlayerBotServiceVerificationResult::Success) {
		if (!purchase && liquidationPlan) {
			++liquidationPlan->nextBatch;
			if (liquidationPlan->nextBatch >= liquidationPlan->batches.size()) {
				liquidationPlan.reset();
				serviceStage = PlayerBotServiceStage::BuySupplies;
			}
			serviceSession.reset();
			if (!liquidationPlan) npcSession.reset();
		} else {
			npcSession.setStep(PlayerBotNpcConversationStep::Ready);
			npcSession.resetRetries();
		}
		PlayerBotServiceCommand command{PlayerBotServiceCommandType::Wait, PlayerBotServiceOutcome::Success};
		command.transaction = result.before;
		command.verification = result;
		return command;
	}
	if (result.result == PlayerBotServiceVerificationResult::Retry) return {PlayerBotServiceCommandType::Wait, PlayerBotServiceOutcome::Retry};
	serviceStage = PlayerBotServiceStage::Failed;
	PlayerBotServiceCommand command{PlayerBotServiceCommandType::Fail,
		result.result == PlayerBotServiceVerificationResult::Mismatch ? PlayerBotServiceOutcome::Rejected : PlayerBotServiceOutcome::Unavailable};
	command.transaction = result.before;
	command.verification = result;
	return command;
}

PlayerBotServiceCommand PlayerBotServiceWorkflow::advanceBank(const PlayerBotServiceObservation& observation,
	const PlayerBotDispositionPolicy& disposition)
{
	const PlayerBotEconomyProvider* banker = nearestBanker(observation.currentPosition);
	if (!banker) {
		if (bankingForSpace) {
			bankingForSpace = false;
			npcSession.reset();
			serviceStage = PlayerBotServiceStage::BuySupplies;
			return {PlayerBotServiceCommandType::Wait, PlayerBotServiceOutcome::Retry};
		}
		serviceStage = PlayerBotServiceStage::Complete;
		return {PlayerBotServiceCommandType::Complete, PlayerBotServiceOutcome::Success};
	}
	targetProvider(banker->id);
	PlayerBotServiceCommand focus = establishNpc(observation, false);
	if (focus.type != PlayerBotServiceCommandType::None) return focus;
	if (!serviceSession.bankDepositComplete()) {
		if (!serviceSession.hasBankDeposit()) serviceSession.beginBankDeposit(observation.money, observation.bankBalance);
		if (serviceSession.bankTransaction().money == 0) {
			serviceSession.markBankDepositComplete();
			if (bankingForSpace) {
				bankingForSpace = false;
				npcSession.reset();
				serviceStage = PlayerBotServiceStage::BuySupplies;
			}
			return {PlayerBotServiceCommandType::Wait, PlayerBotServiceOutcome::Success};
		}
		if (npcSession.step() == PlayerBotNpcConversationStep::Ready) {
			npcSession.setStep(PlayerBotNpcConversationStep::Confirm);
			PlayerBotServiceCommand command{PlayerBotServiceCommandType::DepositAll, PlayerBotServiceOutcome::Pending, banker->id};
			command.transaction = serviceSession.bankTransaction();
			return command;
		}
		if (npcSession.step() == PlayerBotNpcConversationStep::Confirm) {
			npcSession.setStep(PlayerBotNpcConversationStep::Verify);
			return {PlayerBotServiceCommandType::Speak, PlayerBotServiceOutcome::Pending, banker->id, 0, 0, CONST_SLOT_WHEREEVER, "yes"};
		}
		const PlayerBotServiceVerification result = serviceSession.verifyBankDeposit(observation.money, observation.bankBalance, observation.maximumAttempts);
		if (result.result == PlayerBotServiceVerificationResult::Success) {
			serviceSession.markBankDepositComplete();
			npcSession.setStep(PlayerBotNpcConversationStep::Ready);
			if (bankingForSpace) {
				bankingForSpace = false;
				npcSession.reset();
				serviceStage = PlayerBotServiceStage::BuySupplies;
			}
			PlayerBotServiceCommand command{PlayerBotServiceCommandType::Wait, PlayerBotServiceOutcome::Success};
			command.transaction = result.before;
			command.verification = result;
			return command;
		}
		if (result.result == PlayerBotServiceVerificationResult::Rejected) { serviceStage = PlayerBotServiceStage::Failed; return {PlayerBotServiceCommandType::Fail, PlayerBotServiceOutcome::Rejected}; }
		return {PlayerBotServiceCommandType::Wait, PlayerBotServiceOutcome::Retry};
	}
	if (!serviceSession.hasBankWithdrawal()) {
		const uint32_t amount = disposition.bankWithdrawal({0, observation.freeCapacity, observation.money, observation.bankBalance}, observation.goldCoinWeight);
		if (amount == 0) { serviceStage = PlayerBotServiceStage::Complete; return {PlayerBotServiceCommandType::Complete, PlayerBotServiceOutcome::Success}; }
		serviceSession.beginBankWithdrawal(observation.bankBalance, amount);
	}
	if (npcSession.step() == PlayerBotNpcConversationStep::Ready) {
		npcSession.setStep(PlayerBotNpcConversationStep::Confirm);
		PlayerBotServiceCommand command{PlayerBotServiceCommandType::Withdraw, PlayerBotServiceOutcome::Pending, banker->id, 0,
		                                serviceSession.bankTransaction().amount};
		command.transaction = serviceSession.bankTransaction();
		return command;
	}
	if (npcSession.step() == PlayerBotNpcConversationStep::Confirm) {
		npcSession.setStep(PlayerBotNpcConversationStep::Verify);
		return {PlayerBotServiceCommandType::Speak, PlayerBotServiceOutcome::Pending, banker->id, 0, 0, CONST_SLOT_WHEREEVER, "yes"};
	}
	const PlayerBotServiceVerification result = serviceSession.verifyBankWithdrawal(observation.money, observation.bankBalance, observation.maximumAttempts);
	if (result.result == PlayerBotServiceVerificationResult::Success) {
		serviceStage = PlayerBotServiceStage::Complete;
		PlayerBotServiceCommand command{PlayerBotServiceCommandType::Complete, PlayerBotServiceOutcome::Success};
		command.transaction = result.before;
		command.verification = result;
		return command;
	}
	if (result.result == PlayerBotServiceVerificationResult::Rejected) { serviceStage = PlayerBotServiceStage::Failed; return {PlayerBotServiceCommandType::Fail, PlayerBotServiceOutcome::Rejected}; }
	return {PlayerBotServiceCommandType::Wait, PlayerBotServiceOutcome::Retry};
}

PlayerBotServiceCommand PlayerBotServiceWorkflow::advance(const PlayerBotServiceObservation& observation,
	const PlayerBotEconomyCatalog& catalog, const PlayerBotDispositionPolicy& disposition)
{
	const bool discovered = serviceStage == PlayerBotServiceStage::Discover;
	congestedProviderIds = observation.congestedProviders;
	PlayerBotServiceCommand command = advanceImpl(observation, catalog, disposition);
	if (discovered) command.discoveries = observation.discoveries;
	return command;
}

PlayerBotServiceCommand PlayerBotServiceWorkflow::advanceImpl(const PlayerBotServiceObservation& observation,
	const PlayerBotEconomyCatalog& catalog, const PlayerBotDispositionPolicy& disposition)
{
	if (serviceStage == PlayerBotServiceStage::Failed) return {PlayerBotServiceCommandType::Fail, PlayerBotServiceOutcome::Rejected};
	if (serviceStage == PlayerBotServiceStage::Complete) return {PlayerBotServiceCommandType::Complete, PlayerBotServiceOutcome::Success};
	observeProviders(observation.shops, observation.bankers);
	if (serviceStage == PlayerBotServiceStage::Discover) {
		serviceStage = serviceIntent == PlayerBotServiceIntent::ResupplyWithLocalSale ?
			PlayerBotServiceStage::SellLoot : PlayerBotServiceStage::BuySupplies;
	}
	if (serviceStage == PlayerBotServiceStage::SellLoot) {
		if (serviceSession.hasShopTransaction()) return verifyShop(observation, false);
		if (liquidationPlan) {
			const PlayerBotServiceLiquidationPlan& plan = *liquidationPlan;
			if (plan.nextBatch >= plan.batches.size()) {
				liquidationPlan.reset();
				serviceStage = PlayerBotServiceStage::BuySupplies;
				return advanceImpl(observation, catalog, disposition);
			}
			const PlayerBotServiceLiquidationBatch& batch = plan.batches[plan.nextBatch];
			const PlayerBotEconomyProvider* selected = provider(plan.providerId, true);
			if (!selected || unavailableProviderIds.find(plan.providerId) != unavailableProviderIds.end()) {
				serviceStage = PlayerBotServiceStage::Failed;
				return {PlayerBotServiceCommandType::Fail, PlayerBotServiceOutcome::Unavailable, plan.providerId};
			}
			auto offer = std::find_if(selected->offers.begin(), selected->offers.end(), [&batch](const auto& value) {
				return value.itemId == batch.itemId && value.sellPrice == batch.price && value.subType == batch.subType;
			});
			if (offer == selected->offers.end()) {
				serviceStage = PlayerBotServiceStage::Failed;
				return {PlayerBotServiceCommandType::Fail, PlayerBotServiceOutcome::Unavailable, plan.providerId};
			}
			targetProvider(plan.providerId);
			PlayerBotServiceCommand focus = establishNpc(observation, true);
			if (focus.type != PlayerBotServiceCommandType::None) return focus;
			const uint32_t backpack = observation.backpackSaleCounts.count(batch.itemId) ? observation.backpackSaleCounts.at(batch.itemId) : 0;
			if (backpack < batch.count) {
				serviceStage = PlayerBotServiceStage::Failed;
				return {PlayerBotServiceCommandType::Fail, PlayerBotServiceOutcome::Unavailable, plan.providerId};
			}
			const uint32_t inventory = observation.inventoryCounts.count(batch.itemId) ? observation.inventoryCounts.at(batch.itemId) : 0;
			const PlayerBotServiceTransaction transaction{batch.itemId, batch.count, inventory, observation.money,
				observation.bankBalance, batch.price, batch.subType};
			serviceSession.beginShopTransaction(transaction);
			PlayerBotServiceCommand command{PlayerBotServiceCommandType::Sell, PlayerBotServiceOutcome::Pending,
				plan.providerId, batch.itemId, batch.count};
			command.subType = batch.subType;
			command.transaction = transaction;
			return command;
		}
		const PlayerBotEconomyProvider* selected = nullptr;
		uint16_t itemId = 0;
		uint32_t price = 0;
		uint32_t selectedDistance = std::numeric_limits<uint32_t>::max();
		int64_t selectedUtility = std::numeric_limits<int64_t>::min();
		for (const bool allowCongested : {false, true}) {
		if (selected) break;
		for (const auto& shop : shopProviders) for (const auto& offer : shop.offers) {
			if (unavailableProviderIds.find(shop.id) != unavailableProviderIds.end()) continue;
			if (!allowCongested && congestedProviderIds.count(shop.id)) continue;
			if (providersRequiringNpcTravel.find(shop.id) != providersRequiringNpcTravel.end()) continue;
			auto count = observation.inventoryCounts.find(offer.itemId);
			if (offer.sellPrice == 0 || count == observation.inventoryCounts.end() || count->second == 0) continue;
			const uint32_t backpackCount = observation.backpackSaleCounts.count(offer.itemId) ?
			    observation.backpackSaleCounts.at(offer.itemId) : 0;
			const bool slotted = std::any_of(observation.slottedSaleItems.begin(), observation.slottedSaleItems.end(),
			    [&offer](const PlayerBotServiceSlottedItem& item) {
				    return item.itemId == offer.itemId && item.count != 0;
			    });
			if (backpackCount == 0 && !slotted) continue;
			const uint32_t geometricDistance = std::max(Position::getDistanceX(observation.currentPosition, shop.position),
			                                   Position::getDistanceY(observation.currentPosition, shop.position)) +
				(observation.currentPosition.z == shop.position.z ? 0 :
				 32 * Position::getDistanceZ(observation.currentPosition, shop.position));
			const auto validatedRoute = providerRouteCosts.find(shop.id);
			const uint32_t distance = validatedRoute == providerRouteCosts.end() ? geometricDistance : validatedRoute->second;
			const int64_t utility = providerUtilityPolicy.score(
				static_cast<uint64_t>(offer.sellPrice) * count->second, distance, providerUtilityProfile);
			if (!selected || utility > selectedUtility ||
			    (utility == selectedUtility && (distance < selectedDistance ||
			     (distance == selectedDistance && offer.sellPrice > price)))) {
				selected = &shop;
				itemId = offer.itemId;
				price = offer.sellPrice;
				selectedDistance = distance;
				selectedUtility = utility;
			}
		}
		}
		if (!selected) { serviceStage = PlayerBotServiceStage::BuySupplies; return advanceImpl(observation, catalog, disposition); }
		targetProvider(selected->id);
		PlayerBotServiceCommand focus = establishNpc(observation, true);
		if (focus.type != PlayerBotServiceCommandType::None) return focus;
		const uint32_t backpack = observation.backpackSaleCounts.count(itemId) ? observation.backpackSaleCounts.at(itemId) : 0;
		if (pendingSlottedItem != 0) return advanceSlottedSale(observation, itemId);
		if (backpack == 0) return advanceSlottedSale(observation, itemId);
		auto offer = std::find_if(selected->offers.begin(), selected->offers.end(), [itemId](const auto& value) {
			return value.itemId == itemId && value.sellPrice != 0;
		});
		if (offer == selected->offers.end()) { serviceStage = PlayerBotServiceStage::Failed; return {PlayerBotServiceCommandType::Fail, PlayerBotServiceOutcome::Unavailable}; }
		const PlayerBotServiceTransaction transaction{itemId, std::min<uint32_t>(100, backpack), observation.inventoryCounts.at(itemId),
			observation.money, observation.bankBalance, offer->sellPrice, offer->subType};
		serviceSession.beginShopTransaction(transaction);
		PlayerBotServiceCommand command{PlayerBotServiceCommandType::Sell, PlayerBotServiceOutcome::Pending, selected->id, itemId, transaction.amount};
		command.subType = offer->subType;
		command.transaction = transaction;
		return command;
	}
	if (serviceStage == PlayerBotServiceStage::BuySupplies) {
		if (serviceSession.hasShopTransaction()) return verifyShop(observation, true);
		std::vector<PlayerBotEconomySupplyRequest> requests;
		std::vector<std::pair<const PlayerBotEconomyProvider*, const PlayerBotEconomyOffer*>> offers;
		for (const PlayerBotServiceSupply& supply : observation.supplies) {
			const uint32_t count = observation.inventoryCounts.count(supply.itemId) ? observation.inventoryCounts.at(supply.itemId) : 0;
			requests.push_back({count, 0, supply.weight, supply.returnThreshold, supply.restockTarget, supply.safetyFloor});
			offers.emplace_back(nullptr, nullptr);
			if (count >= supply.restockTarget) continue;
			const uint32_t floor = supply.returnThreshold == UINT32_MAX ? 0 :
			    std::max(supply.safetyFloor, supply.returnThreshold + 1);
			const bool mandatory = supply.returnThreshold == UINT32_MAX || count < floor;
			const uint16_t itemId = supply.itemId;
			const PlayerBotEconomyProvider* selected = offerProvider(itemId, true, observation.currentPosition, catalog);
			if (!selected) {
				if (!mandatory) continue;
				serviceStage = PlayerBotServiceStage::Failed;
				return {PlayerBotServiceCommandType::Fail, PlayerBotServiceOutcome::Unavailable};
			}
			auto offer = std::find_if(selected->offers.begin(), selected->offers.end(), [itemId](const auto& value) { return value.itemId == itemId && value.buyPrice != 0; });
			if (offer == selected->offers.end()) {
				if (!mandatory) continue;
				serviceStage = PlayerBotServiceStage::Failed;
				return {PlayerBotServiceCommandType::Fail, PlayerBotServiceOutcome::Unavailable};
			}
			requests.back().unitPrice = offer->buyPrice;
			offers.back() = {selected, &*offer};
		}
		// Buying supplies must not immediately force a depot return with only
		// protected items to carry. All kinds share the remaining capacity.
		const uint32_t purchaseCapacity = observation.freeCapacity > observation.supplyCapacityReserve ?
		    observation.freeCapacity - observation.supplyCapacityReserve : 0;
		// Reserve every kind's floor, including stock at separate suppliers,
		// before optional preferred stock can compete with full top-ups.
		// Reuse the ordinary cash-reserve and partial-purchase policy in both
		// passes; a preference must never become an insufficient-funds floor.
		auto preferredRequests = requests;
		bool hasPreference = false;
		for (size_t index = 0; index < requests.size(); ++index) {
			const auto& supply = observation.supplies[index];
			if (supply.preferredStock != 0) hasPreference = true;
			const auto& request = requests[index];
			const uint32_t floor = request.returnThreshold == UINT32_MAX ? 0 :
			    std::max(request.safetyFloor, request.returnThreshold + 1);
			preferredRequests[index].restockTarget = std::min(request.restockTarget,
			    std::max(floor, supply.preferredStock));
		}
		auto restock = disposition.restockSupplies(hasPreference ? preferredRequests : requests,
		    purchaseCapacity, observation.money, observation.bankBalance, survivalRestock, observation.optionalPurchaseReserve);
		if (hasPreference && std::none_of(restock.begin(), restock.end(),
		    [](const auto& decision) { return decision.insufficientFunds; })) {
			uint64_t remainingFunds = observation.money + observation.bankBalance;
			uint32_t remainingCapacity = purchaseCapacity;
			auto fullRequests = requests;
			for (size_t index = 0; index < requests.size(); ++index) {
				fullRequests[index].itemCount += restock[index].amount;
				remainingFunds -= static_cast<uint64_t>(restock[index].amount) * requests[index].unitPrice;
				remainingCapacity -= restock[index].amount * requests[index].unitWeight;
			}
			const auto topUps = disposition.restockSupplies(fullRequests, remainingCapacity,
			    remainingFunds, 0, survivalRestock, observation.optionalPurchaseReserve);
			for (size_t index = 0; index < restock.size(); ++index) {
				restock[index].amount += topUps[index].amount;
				restock[index].insufficientFunds = topUps[index].insufficientFunds;
			}
		}
		for (size_t index = 0; index < restock.size(); ++index) {
			if (restock[index].insufficientFunds) {
				serviceStage = PlayerBotServiceStage::Failed;
				PlayerBotServiceCommand command{PlayerBotServiceCommandType::Fail, PlayerBotServiceOutcome::InsufficientFunds};
				command.itemId = observation.supplies[index].itemId;
				return command;
			}
			if (restock[index].amount == 0) continue;
			const auto [selected, offer] = offers[index];
			const uint32_t amount = std::min(restock[index].amount, maximumShopTransactionAmount);
			if (amount > observation.supplies[index].availableSlotUnits &&
			    observation.money > 0 && !serviceSession.bankDepositComplete() &&
			    nearestBanker(observation.currentPosition) != nullptr) {
				bankingForSpace = true;
				npcSession.reset();
				serviceStage = PlayerBotServiceStage::Bank;
				return advanceBank(observation, disposition);
			}
			targetProvider(selected->id);
			PlayerBotServiceCommand focus = establishNpc(observation, true);
			if (focus.type != PlayerBotServiceCommandType::None) return focus;
			const PlayerBotServiceTransaction transaction{offer->itemId, amount, requests[index].itemCount, observation.money,
				observation.bankBalance, offer->buyPrice, offer->subType};
			serviceSession.beginShopTransaction(transaction);
			PlayerBotServiceCommand command{PlayerBotServiceCommandType::Buy, PlayerBotServiceOutcome::Pending, selected->id, offer->itemId, amount};
			command.subType = offer->subType;
			command.transaction = transaction;
			return command;
		}
		serviceStage = serviceIntent == PlayerBotServiceIntent::PreparationPurchase ?
		    PlayerBotServiceStage::Complete : PlayerBotServiceStage::Bank;
		return advanceImpl(observation, catalog, disposition);
	}
	return advanceBank(observation, disposition);
}

} // namespace playerbot
