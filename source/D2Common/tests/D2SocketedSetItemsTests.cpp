// Socketable set items (not in the original game): set items socketed in the wearer's equipped items count toward their sets.
// These tests build units, inventories and set records by hand; they need neither the original DLLs nor the game's data files.

#include <doctest.h>

#include <D2DataTbls.h>
#include <D2Inventory.h>
#include <D2Items.h>
#include <DataTbls/ItemsTbls.h>
#include <Units/Item.h>
#include <Units/Units.h>

#include <memory>
#include <vector>

namespace
{
	constexpr int kSetId = 0;
	constexpr int kOtherSetId = 1;

	// SetItems.txt rows: four pieces of set 0 (the indices 0..3 in the set), one piece of set 1.
	// ITEMS_GetSetItemsMask looks up Sets.txt through DATATBLS_GetSetsTxtRecordFromSetItemId(nSetId), as the original does: row nSetId of
	// SetItems.txt must name a set that exists, which rows 0 and 1 do.
	struct SetTablesFixture
	{
		D2SetItemsTxt setItems[5] = {};
		D2SetsTxt sets[2] = {};

		D2SetItemsTxt* pSavedSetItems;
		int nSavedSetItemsCount;
		D2SetsTxt* pSavedSets;
		int nSavedSetsCount;

		SetTablesFixture()
		{
			for (int i = 0; i < 4; ++i)
			{
				setItems[i].wSetItemId = (uint16_t)i;
				setItems[i].nSetId = kSetId;
				setItems[i].nSetItems = (int16_t)i;
			}
			setItems[4].wSetItemId = 4;
			setItems[4].nSetId = kOtherSetId;
			setItems[4].nSetItems = 0;

			sets[0].wSetId = kSetId;
			sets[0].nSetItems = 4;
			sets[1].wSetId = kOtherSetId;
			sets[1].nSetItems = 2;

			pSavedSetItems = sgptDataTables->pSetItemsTxt;
			nSavedSetItemsCount = sgptDataTables->nSetItemsTxtRecordCount;
			pSavedSets = sgptDataTables->pSetsTxt;
			nSavedSetsCount = sgptDataTables->nSetsTxtRecordCount;

			sgptDataTables->pSetItemsTxt = setItems;
			sgptDataTables->nSetItemsTxtRecordCount = 5;
			sgptDataTables->pSetsTxt = sets;
			sgptDataTables->nSetsTxtRecordCount = 2;
		}

		~SetTablesFixture()
		{
			sgptDataTables->pSetItemsTxt = pSavedSetItems;
			sgptDataTables->nSetItemsTxtRecordCount = nSavedSetItemsCount;
			sgptDataTables->pSetsTxt = pSavedSets;
			sgptDataTables->nSetsTxtRecordCount = nSavedSetsCount;
		}
	};

	// Units and inventories owned by the test, linked as D2Common links them: each item in its parent inventory's list, nNodePosOther its
	// node page (3 the equip page; 1, the storage page, for a socketed item, as INVENTORY_PlaceItemInSocket sets it).
	struct World
	{
		std::vector<std::unique_ptr<D2UnitStrc>> units;
		std::vector<std::unique_ptr<D2ItemDataStrc>> itemDatas;
		std::vector<std::unique_ptr<D2InventoryStrc>> inventories;

		D2InventoryStrc* NewInventory(D2UnitStrc* pOwner)
		{
			inventories.push_back(std::make_unique<D2InventoryStrc>());
			D2InventoryStrc* pInventory = inventories.back().get();
			*pInventory = {};
			pInventory->dwSignature = D2C_InventoryHeader;
			pInventory->pOwner = pOwner;
			pOwner->pInventory = pInventory;
			return pInventory;
		}

		D2UnitStrc* NewPlayer()
		{
			units.push_back(std::make_unique<D2UnitStrc>());
			D2UnitStrc* pPlayer = units.back().get();
			*pPlayer = {};
			pPlayer->dwUnitType = UNIT_PLAYER;
			NewInventory(pPlayer);
			return pPlayer;
		}

		D2UnitStrc* NewItem(int nQuality, int nFileIndex)
		{
			units.push_back(std::make_unique<D2UnitStrc>());
			D2UnitStrc* pItem = units.back().get();
			*pItem = {};
			pItem->dwUnitType = UNIT_ITEM;

			itemDatas.push_back(std::make_unique<D2ItemDataStrc>());
			D2ItemDataStrc* pItemData = itemDatas.back().get();
			*pItemData = {};
			pItemData->dwQualityNo = nQuality;
			pItemData->dwFileIndex = nFileIndex;
			pItem->pItemData = pItemData;
			return pItem;
		}

		static void Link(D2InventoryStrc* pInventory, D2UnitStrc* pItem, int nNodePage)
		{
			D2ItemExtraDataStrc* pExtraData = &pItem->pItemData->pExtraData;
			pExtraData->pParentInv = pInventory;
			pExtraData->nNodePosOther = (char)nNodePage;
			pExtraData->pPreviousItem = pInventory->pLastItem;
			if (pInventory->pLastItem)
			{
				pInventory->pLastItem->pItemData->pExtraData.pNextItem = pItem;
			}
			else
			{
				pInventory->pFirstItem = pItem;
			}
			pInventory->pLastItem = pItem;
			++pInventory->dwItemCount;
		}

		// An item equipped by pWearer at nBodyLoc.
		D2UnitStrc* Equip(D2UnitStrc* pWearer, int nQuality, int nFileIndex, uint8_t nBodyLoc)
		{
			D2UnitStrc* pItem = NewItem(nQuality, nFileIndex);
			pItem->pItemData->nBodyLoc = nBodyLoc;
			Link(pWearer->pInventory, pItem, NODEPAGE_EQUIP);
			return pItem;
		}

		// A set item (SetItems.txt row nFileIndex) socketed in pHost.
		D2UnitStrc* Socket(D2UnitStrc* pHost, int nFileIndex)
		{
			if (!pHost->pInventory)
			{
				NewInventory(pHost);
			}
			D2UnitStrc* pItem = NewItem(ITEMQUAL_SET, nFileIndex);
			Link(pHost->pInventory, pItem, NODEPAGE_STORAGE);
			return pItem;
		}
	};
}

TEST_SUITE("D2SocketedSetItemsTests")
{
	TEST_CASE_FIXTURE(SetTablesFixture, "ITEMS_GetSocketHost names the item a socketed item sits in")
	{
		World world;
		D2UnitStrc* pPlayer = world.NewPlayer();
		D2UnitStrc* pHelm = world.Equip(pPlayer, ITEMQUAL_RARE, 0, BODYLOC_HEAD);
		D2UnitStrc* pJewel = world.Socket(pHelm, 0);

		CHECK(ITEMS_GetSocketHost(pJewel) == pHelm);
		CHECK(ITEMS_GetSocketHost(pHelm) == nullptr);
		CHECK(ITEMS_GetSocketHost(pPlayer) == nullptr);
		CHECK(ITEMS_GetSocketHost(nullptr) == nullptr);
	}

	TEST_CASE_FIXTURE(SetTablesFixture, "ITEMS_HasSocketedSetItems finds set items in sockets only")
	{
		World world;
		D2UnitStrc* pPlayer = world.NewPlayer();
		D2UnitStrc* pHelm = world.Equip(pPlayer, ITEMQUAL_UNIQUE, 0, BODYLOC_HEAD);
		D2UnitStrc* pArmor = world.Equip(pPlayer, ITEMQUAL_NORMAL, 0, BODYLOC_TORSO);
		D2UnitStrc* pShield = world.Equip(pPlayer, ITEMQUAL_NORMAL, 0, BODYLOC_LARM);

		world.Socket(pHelm, 1);
		D2UnitStrc* pMagicJewel = world.NewItem(ITEMQUAL_MAGIC, 0);
		world.NewInventory(pArmor);
		World::Link(pArmor->pInventory, pMagicJewel, NODEPAGE_STORAGE);

		CHECK(ITEMS_HasSocketedSetItems(pHelm));
		CHECK_FALSE(ITEMS_HasSocketedSetItems(pArmor));
		CHECK_FALSE(ITEMS_HasSocketedSetItems(pShield));
		CHECK_FALSE(ITEMS_HasSocketedSetItems(pPlayer));
	}

	TEST_CASE_FIXTURE(SetTablesFixture, "ITEMS_IsActiveSocketSetHost accepts equipped hosts of any quality only")
	{
		World world;
		D2UnitStrc* pPlayer = world.NewPlayer();
		D2UnitStrc* pOtherPlayer = world.NewPlayer();

		const int qualities[] = { ITEMQUAL_INFERIOR, ITEMQUAL_NORMAL, ITEMQUAL_SUPERIOR, ITEMQUAL_MAGIC, ITEMQUAL_SET, ITEMQUAL_RARE, ITEMQUAL_UNIQUE, ITEMQUAL_CRAFT, ITEMQUAL_TEMPERED };
		for (const int nQuality : qualities)
		{
			D2UnitStrc* pHost = world.Equip(pPlayer, nQuality, 0, BODYLOC_HEAD);
			CHECK(ITEMS_IsActiveSocketSetHost(pPlayer, pHost));
			CHECK_FALSE(ITEMS_IsActiveSocketSetHost(pOtherPlayer, pHost));
		}

		D2UnitStrc* pSwitchWeapon = world.Equip(pPlayer, ITEMQUAL_RARE, 0, BODYLOC_SWRARM);
		D2UnitStrc* pSwitchShield = world.Equip(pPlayer, ITEMQUAL_RARE, 0, BODYLOC_SWLARM);
		CHECK_FALSE(ITEMS_IsActiveSocketSetHost(pPlayer, pSwitchWeapon));
		CHECK_FALSE(ITEMS_IsActiveSocketSetHost(pPlayer, pSwitchShield));

		D2UnitStrc* pBroken = world.Equip(pPlayer, ITEMQUAL_RARE, 0, BODYLOC_TORSO);
		pBroken->pItemData->dwItemFlags |= IFLAG_BROKEN;
		CHECK_FALSE(ITEMS_IsActiveSocketSetHost(pPlayer, pBroken));

		D2UnitStrc* pUnusable = world.Equip(pPlayer, ITEMQUAL_RARE, 0, BODYLOC_FEET);
		pUnusable->pItemData->dwItemFlags |= IFLAG_NOEQUIP;
		CHECK_FALSE(ITEMS_IsActiveSocketSetHost(pPlayer, pUnusable));

		D2UnitStrc* pStored = world.NewItem(ITEMQUAL_RARE, 0);
		World::Link(pPlayer->pInventory, pStored, NODEPAGE_STORAGE);
		CHECK_FALSE(ITEMS_IsActiveSocketSetHost(pPlayer, pStored));
	}

	TEST_CASE_FIXTURE(SetTablesFixture, "ITEMS_GetSetItemsMask counts socketed pieces of active hosts")
	{
		World world;
		D2UnitStrc* pPlayer = world.NewPlayer();
		D2UnitStrc* pHelm = world.Equip(pPlayer, ITEMQUAL_RARE, 0, BODYLOC_HEAD);
		D2UnitStrc* pArmor = world.Equip(pPlayer, ITEMQUAL_UNIQUE, 0, BODYLOC_TORSO);

		D2UnitStrc* pJewel0 = world.Socket(pHelm, 0);
		D2UnitStrc* pJewel1 = world.Socket(pHelm, 1);
		D2UnitStrc* pJewel2 = world.Socket(pArmor, 2);

		SUBCASE("pieces across hosts make one set")
		{
			CHECK(ITEMS_GetSetItemsMask(pPlayer, pJewel0, TRUE) == 0b0111u);
			CHECK(ITEMS_GetSetItemsMask(pPlayer, pJewel2, TRUE) == 0b0111u);
		}

		SUBCASE("the input piece is left out unless asked for")
		{
			CHECK(ITEMS_GetSetItemsMask(pPlayer, pJewel0, FALSE) == 0b0110u);
			CHECK(ITEMS_GetSetItemsMask(pPlayer, pJewel1, FALSE) == 0b0101u);
		}

		SUBCASE("a duplicate piece counts once")
		{
			world.Socket(pArmor, 0);
			CHECK(ITEMS_GetSetItemsMask(pPlayer, pJewel0, TRUE) == 0b0111u);
		}

		SUBCASE("a piece of another set does not count")
		{
			world.Socket(pArmor, 4);
			CHECK(ITEMS_GetSetItemsMask(pPlayer, pJewel0, TRUE) == 0b0111u);
		}

		SUBCASE("a host given as the wearer stands for its wearer")
		{
			CHECK(ITEMS_GetSetItemsMask(pHelm, pJewel0, TRUE) == 0b0111u);
		}

		SUBCASE("a broken host counts nothing")
		{
			pArmor->pItemData->dwItemFlags |= IFLAG_BROKEN;
			CHECK(ITEMS_GetSetItemsMask(pPlayer, pJewel0, TRUE) == 0b0011u);
		}

		SUBCASE("a host on the weapon-switch slots counts nothing")
		{
			pArmor->pItemData->nBodyLoc = BODYLOC_SWLARM;
			CHECK(ITEMS_GetSetItemsMask(pPlayer, pJewel0, TRUE) == 0b0011u);
		}

		SUBCASE("a host the wearer cannot use counts nothing")
		{
			pArmor->pItemData->dwItemFlags |= IFLAG_NOEQUIP;
			CHECK(ITEMS_GetSetItemsMask(pPlayer, pJewel0, TRUE) == 0b0011u);
		}
	}

	TEST_CASE_FIXTURE(SetTablesFixture, "ITEMS_GetSetItemsMask mixes socketed pieces with set items worn on the body")
	{
		World world;
		D2UnitStrc* pPlayer = world.NewPlayer();
		D2UnitStrc* pWornPiece = world.Equip(pPlayer, ITEMQUAL_SET, 3, BODYLOC_GLOVES);
		D2UnitStrc* pHelm = world.Equip(pPlayer, ITEMQUAL_RARE, 0, BODYLOC_HEAD);
		D2UnitStrc* pJewel0 = world.Socket(pHelm, 0);

		CHECK(ITEMS_GetSetItemsMask(pPlayer, pWornPiece, TRUE) == 0b1001u);
		CHECK(ITEMS_GetSetItemsMask(pPlayer, pJewel0, TRUE) == 0b1001u);
		CHECK(ITEMS_GetSetItemsMask(pPlayer, pWornPiece, FALSE) == 0b0001u);

		SUBCASE("a set item host's own piece and its socketed pieces both count")
		{
			D2UnitStrc* pSetHost = world.Equip(pPlayer, ITEMQUAL_SET, 2, BODYLOC_TORSO);
			world.Socket(pSetHost, 1);
			CHECK(ITEMS_GetSetItemsMask(pPlayer, pJewel0, TRUE) == 0b1111u);
		}
	}

	TEST_CASE_FIXTURE(SetTablesFixture, "ITEMS_GetSetItemsMask ignores pieces in hosts that are not equipped")
	{
		World world;
		D2UnitStrc* pPlayer = world.NewPlayer();
		D2UnitStrc* pStoredHost = world.NewItem(ITEMQUAL_RARE, 0);
		World::Link(pPlayer->pInventory, pStoredHost, NODEPAGE_STORAGE);
		D2UnitStrc* pJewel0 = world.Socket(pStoredHost, 0);
		world.Socket(pStoredHost, 1);

		CHECK(ITEMS_GetSetItemsMask(pPlayer, pJewel0, TRUE) == 0u);
		CHECK(ITEMS_GetSetItemsMask(pPlayer, pJewel0, FALSE) == 0u);
	}
}
