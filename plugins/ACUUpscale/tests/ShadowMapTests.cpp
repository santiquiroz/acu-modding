#include "../src/ShadowMap.h"

#include <cstdio>

namespace
{
int Fail(const char* message)
{
    std::printf("FAIL %s\n", message);
    return 1;
}

int TestClaimFindRelease()
{
    ShadowMap::Pool<> pool;
    int context = 0;
    int resource = 0;
    int real = 0;
    auto* slot = pool.Claim(&context, &resource, &real, sizeof(real));
    if (!slot)
    {
        return Fail("ClaimFindRelease claim");
    }
    if (pool.Find(&context, &resource) != slot)
    {
        return Fail("ClaimFindRelease find");
    }
    if (slot->real != &real || slot->bytes != sizeof(real))
    {
        return Fail("ClaimFindRelease metadata");
    }
    pool.Release(*slot);
    if (pool.Find(&context, &resource))
    {
        return Fail("ClaimFindRelease release");
    }
    return 0;
}

int TestNestedResources()
{
    ShadowMap::Pool<> pool;
    int context = 0;
    int resources[2]{};
    auto* first = pool.Claim(&context, &resources[0], &resources[0], sizeof(int));
    auto* second = pool.Claim(&context, &resources[1], &resources[1], sizeof(int));
    if (!first || !second || first == second)
    {
        return Fail("NestedResources claim");
    }
    if (pool.Find(&context, &resources[0]) != first || pool.Find(&context, &resources[1]) != second)
    {
        return Fail("NestedResources find");
    }
    pool.Release(*second);
    if (pool.Find(&context, &resources[0]) != first)
    {
        return Fail("NestedResources retained");
    }
    pool.Release(*first);
    return 0;
}

int TestSharedResource()
{
    ShadowMap::Pool<> pool;
    int contexts[2]{};
    int resource = 0;
    auto* first = pool.Claim(&contexts[0], &resource, &resource, sizeof(resource));
    auto* second = pool.Claim(&contexts[1], &resource, &resource, sizeof(resource));
    if (!first || !second || first == second)
    {
        return Fail("SharedResource claim");
    }
    if (pool.Find(&contexts[0], &resource) != first || pool.Find(&contexts[1], &resource) != second)
    {
        return Fail("SharedResource find");
    }
    pool.Release(*first);
    if (pool.Find(&contexts[1], &resource) != second)
    {
        return Fail("SharedResource retained");
    }
    pool.Release(*second);
    return 0;
}

int TestExhaustion()
{
    ShadowMap::Pool<> pool;
    int context = 0;
    int resources[ShadowMap::kSlotCount + 1]{};
    for (size_t i = 0; i < ShadowMap::kSlotCount; ++i)
    {
        if (!pool.Claim(&context, &resources[i], &resources[i], sizeof(int)))
        {
            return Fail("Exhaustion capacity");
        }
    }
    if (pool.Claim(&context, &resources[ShadowMap::kSlotCount], &context, sizeof(int)))
    {
        return Fail("Exhaustion overflow");
    }
    return 0;
}

int TestReuse()
{
    ShadowMap::Pool<> pool;
    int contexts[2]{};
    int resources[2]{};
    auto* first = pool.Claim(&contexts[0], &resources[0], &resources[0], sizeof(int));
    if (!first)
    {
        return Fail("Reuse claim");
    }
    pool.Release(*first);
    auto* reused = pool.Claim(&contexts[0], &resources[1], &resources[1], sizeof(resources));
    if (reused != first || pool.Find(&contexts[0], &resources[1]) != reused)
    {
        return Fail("Reuse slot");
    }
    if (pool.Find(&contexts[0], &resources[0]) || reused->real != &resources[1]
        || reused->bytes != sizeof(resources))
    {
        return Fail("Reuse metadata");
    }
    pool.Release(*reused);
    return 0;
}
}

int main()
{
    if (const int failed = TestClaimFindRelease())
    {
        return failed;
    }
    if (const int failed = TestNestedResources())
    {
        return failed;
    }
    if (const int failed = TestSharedResource())
    {
        return failed;
    }
    if (const int failed = TestExhaustion())
    {
        return failed;
    }
    if (const int failed = TestReuse())
    {
        return failed;
    }
    std::printf("ShadowMapTests OK\n");
    return 0;
}
