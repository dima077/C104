void test_function()
{
    int traversal_depth = 0;
    while (1)
    {
        // do something
    }

    WlfsAssert(dev->update_list[first_update].valid == false);
    while (first_update < dev->num_updates && !dev->update_list[first_update].valid)
    {
        first_update++;
    }

    s = phys_clusterslotcount(dev->psl) - 1;
    while (phys_slotiserased(dev->psl, c, s))
    {
        s--;
    }

    // This should already have blank line - no change needed
    int x = 5;

    while (x > 0)
    {
        x--;
    }

    // After closing brace
    }
    while (another_condition)
    {
        do_something();
    }
	
	if (head != NULL)
    {
        curnode = *head;
        depth   = treedepth;
    }
    else if (type == LogBlockTypeData)
    {
        curnode = dev->data_tree_head;
        depth   = dev->data_tree_depth;
    }
    else
    {
        WlfsAssert(type == LogBlockTypeMetadata);
        curnode = dev->meta_tree_head;
        depth   = dev->meta_tree_depth;
    }
    while (cur_level < depth)
    {
        size_t idx = ((logblock / exponentiate(DMAP_NODE_ENTRIES(dev->psl), depth - cur_level - 1)) % DMAP_NODE_ENTRIES(dev->psl));
        const uint64_t* dirents;
        const void* node;
        LBN nodemeta;
	}
}
