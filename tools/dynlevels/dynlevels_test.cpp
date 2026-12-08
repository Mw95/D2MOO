// DYNENV: determinism test for the dynamic level generation's pure parts (Plan 4c): the random stream and the cave map.
// The server and every client build each map on their own from the game seed, so the same input must give the same output everywhere:
// in two runs, in 32 and 64 bit builds, and across compilers. Run tools/dynlevels/run.sh.
#include "Drlg/D2DrlgDynLayout.h"

#include <cstdio>
#include <cstring>
#include <set>
#include <string>

static int gnFailures = 0;

#define CHECK(cond, ...) do { if (!(cond)) { ++gnFailures; std::printf("FAIL: " __VA_ARGS__); std::printf("\n"); } } while (0)

static uint32_t Fnv(uint32_t h, const void* p, size_t n)
{
	const uint8_t* b = (const uint8_t*)p;
	for (size_t i = 0; i < n; ++i)
	{
		h = (h ^ b[i]) * 16777619u;
	}
	return h;
}

struct Params { const char* szName; int nRooms, nFill, nSteps, nBirth, nSurvive; };

// The stock MazeLayouts.txt rows' parameters, with the original room counts of the levels they are used for (roughly 15 to 30 rooms).
static const Params gParams[] =
{
	{ "cave", 20, 50, 2, 5, 4 },
	{ "hole", 20, 45, 1, 5, 3 },
	{ "pit", 20, 55, 2, 5, 4 },
	{ "cave-large", 33, 50, 2, 5, 4 },
};

static bool Connected(const uint8_t* pCells, int nSize)
{
	const int nCenter = nSize / 2;
	uint8_t pSeen[DRLGDYN_CAVE_MAX_SIZE * DRLGDYN_CAVE_MAX_SIZE] = {};
	int pStack[DRLGDYN_CAVE_MAX_SIZE * DRLGDYN_CAVE_MAX_SIZE];
	int nStack = 0;
	pStack[nStack++] = nCenter * nSize + nCenter;
	pSeen[nCenter * nSize + nCenter] = 1;
	while (nStack)
	{
		const int c = pStack[--nStack];
		const int x = c % nSize, y = c / nSize;
		const int n[4] = { c - 1, c + 1, c - nSize, c + nSize };
		const bool ok[4] = { x > 0, x < nSize - 1, y > 0, y < nSize - 1 };
		for (int i = 0; i < 4; ++i)
		{
			if (ok[i] && pCells[n[i]] && !pSeen[n[i]])
			{
				pSeen[n[i]] = 1;
				pStack[nStack++] = n[i];
			}
		}
	}
	for (int i = 0; i < nSize * nSize; ++i)
	{
		if (pCells[i] && !pSeen[i])
		{
			return false;
		}
	}
	return true;
}

int main(int argc, char** argv)
{
	const bool bVerbose = argc > 1 && !std::strcmp(argv[1], "-v");
	uint32_t nChecksum = 2166136261u;

	// The random stream and hash.
	for (uint32_t i = 0; i < 64; ++i)
	{
		const uint32_t h = DRLGDYN_Hash(0x12345678u + i, i * 7, i * 13);
		nChecksum = Fnv(nChecksum, &h, sizeof(h));
		CHECK(h == DRLGDYN_Hash(0x12345678u + i, i * 7, i * 13), "hash not repeatable");
	}

	for (const Params& p : gParams)
	{
		const int nSize = DRLGDYN_GetCaveMapSize(p.nRooms);
		std::set<std::string> distinct;
		int nTooSmall = 0;
		int nTooLarge = 0;
		long nOpenTotal = 0;
		for (uint32_t nSeed = 1; nSeed <= 2000; ++nSeed)
		{
			uint8_t a[DRLGDYN_CAVE_MAX_SIZE * DRLGDYN_CAVE_MAX_SIZE];
			uint8_t b[DRLGDYN_CAVE_MAX_SIZE * DRLGDYN_CAVE_MAX_SIZE];
			const int nA = DRLGDYN_BuildCaveMap(nSeed * 2654435761u, nSize, p.nFill, p.nSteps, p.nBirth, p.nSurvive, p.nRooms, p.nRooms * 3 / 2, a);
			const int nB = DRLGDYN_BuildCaveMap(nSeed * 2654435761u, nSize, p.nFill, p.nSteps, p.nBirth, p.nSurvive, p.nRooms, p.nRooms * 3 / 2, b);

			CHECK(nA == nB && !std::memcmp(a, b, nSize * nSize), "%s seed %u: two builds differ", p.szName, nSeed);
			CHECK(Connected(a, nSize), "%s seed %u: an open cell is cut off from the centre", p.szName, nSeed);
			CHECK(a[(nSize / 2) * nSize + nSize / 2] == 1, "%s seed %u: the centre is closed", p.szName, nSeed);
			for (int i = 0; i < nSize; ++i)
			{
				CHECK(!a[i] && !a[(nSize - 1) * nSize + i] && !a[i * nSize] && !a[i * nSize + nSize - 1], "%s seed %u: border open", p.szName, nSeed);
			}
			int nCount = 0;
			for (int i = 0; i < nSize * nSize; ++i)
			{
				nCount += a[i];
			}
			CHECK(nCount == nA, "%s seed %u: wrong open count", p.szName, nSeed);

			nTooSmall += nA < p.nRooms;
			nTooLarge += nA > p.nRooms * 3 / 2;
			nOpenTotal += nA;
			distinct.insert(std::string((const char*)a, nSize * nSize));
			nChecksum = Fnv(nChecksum, a, nSize * nSize);

			if (bVerbose && nSeed == 1)
			{
				std::printf("%s, seed 1, %dx%d, %d open:\n", p.szName, nSize, nSize, nA);
				for (int y = 0; y < nSize; ++y)
				{
					for (int x = 0; x < nSize; ++x)
					{
						std::putchar(x == nSize / 2 && y == nSize / 2 ? '@' : (a[y * nSize + x] ? '.' : '#'));
					}
					std::putchar('\n');
				}
			}
		}
		CHECK(distinct.size() >= 1950, "%s: only %zu distinct maps in 2000 seeds", p.szName, distinct.size());
		CHECK(nTooSmall + nTooLarge <= 40, "%s: %d maps outside the wanted size", p.szName, nTooSmall + nTooLarge);
		std::printf("%-10s %2dx%-2d  %4zu/2000 distinct, average %ld open cells; of the %d..%d wanted, %d smaller and %d larger\n",
			p.szName, nSize, nSize, distinct.size(), nOpenTotal / 2000, p.nRooms, p.nRooms * 3 / 2, nTooSmall, nTooLarge);
	}

	std::printf("checksum %08x\n", nChecksum);
	if (argc > 2 && !std::strcmp(argv[1], "--expect"))
	{
		CHECK(std::strtoul(argv[2], nullptr, 16) == nChecksum, "checksum %08x, expected %s: the maps changed", nChecksum, argv[2]);
	}
	std::printf(gnFailures ? "FAILED: %d checks\n" : "OK\n", gnFailures);
	return gnFailures ? 1 : 0;
}
