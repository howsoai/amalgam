#pragma once

//system headers:
#include <algorithm>
#include <cstddef>
#include <limits>
#include <utility>
#include <vector>

//Self-contained clustering for entities.  Cluster and node ids are contiguous integers,
//so the intermediate maps are plain vectors.
//
//Node-id convention used throughout: m is the number of input points being clustered.
//Ids in [0, m) are individual points; ids >= m are internal nodes, where m + k is the
//k-th single-linkage dendrogram node (which later doubles as a condensed-tree cluster
//id).  Testing (id < m) distinguishes a point from an internal node, so one size_t can
//refer uniformly to either.
//
//Size policy: the MINIMUM bounds (min cases, min mass) are enforced inside the
//condensation, where "how many points / how much mass is under this branch" is a
//tree-local, monotone quantity and the guarantee is exact.  The MAXIMUM bounds (max
//cases, max mass) CANNOT be enforced there: AssignClusterIds walks unselected
//descendants up into the nearest selected ancestor, so a cluster's final membership is
//the union of several nodes' leaf sets and is not any single node's subtree.  The maxima
//are therefore enforced on the final labels, by re-partitioning only the groups that
//violate them.  Clusters that fit the bounds are bit-identical to what the density model
//produced.
namespace EntityClustering
{
	struct Edge
	{
		//endpoint point id (< m)
		size_t u;

		//endpoint point id (< m)
		size_t v;

		//mutual-reachability distance between u and v
		double weight;
	};

	//one internal node of the single-linkage dendrogram (one per accepted MST edge)
	struct SingleLinkageNode
	{
		//child node id (point id < m, or internal node id >= m)
		size_t leftChildId;

		//child node id (point id < m, or internal node id >= m)
		size_t rightChildId;

		//mutual-reachability distance at which the children merged
		double weight;

		//summed point weight of this subtree
		double mass;

		//number of points in this subtree
		size_t count;
	};

	//a child node leaving its parent cluster at density level lambda (= 1 / weight)
	struct CondensedEdge
	{
		//cluster id of the parent (>= m)
		size_t parentId;

		//point id (< m) or sub-cluster id (>= m) that departs the parent
		size_t childId;

		//1 / weight at which the child separates from the parent
		double lambda;

		//summed point weight of the child
		double childMass;

		//number of points in the child (1 for a point child)
		size_t childCount;
	};

	//the four optional size bounds, normalised into one object so the call sites cannot
	//drift out of sync.  A minimum of 0 / 0.0 is simply "no lower bound"; a maximum of 0
	//(cases) or 0.0 (mass) means unbounded.
	struct SizePolicy
	{
		size_t min_cases;
		double min_mass;
		size_t max_cases;
		double max_mass;

		//true if a branch holding (count, mass) is allowed to be a cluster
		inline bool accepts_min(double mass, size_t count) const
		{
			return count >= min_cases && mass >= min_mass;
		}

		//true if (count, mass) violates an upper bound
		inline bool exceeds_max(double mass, size_t count) const
		{
			return (max_cases != 0 && count > max_cases)
				|| (max_mass > 0.0 && mass > max_mass);
		}

		inline bool accepts_max(double mass, size_t count) const
		{
			return !exceeds_max(mass, count);
		}

		inline bool has_max() const
		{
			return max_cases != 0 || max_mass > 0.0;
		}
	};

	//Defensive normalisation.  A maximum below its matching minimum can never be met;
	//raising it to the minimum avoids the degenerate case where every cluster is split
	//and then deleted by the minimum filter (which would return all-noise).
	inline SizePolicy NormalizeSizePolicy(size_t min_cluster_cases, double min_cluster_weight,
		size_t max_cluster_cases, double max_cluster_weight)
	{
		SizePolicy p;
		p.min_cases = min_cluster_cases;
		p.min_mass = min_cluster_weight;
		p.max_cases = max_cluster_cases;
		p.max_mass = max_cluster_weight;
		if(p.max_cases != 0 && p.max_cases < p.min_cases)
			p.max_cases = p.min_cases;
		if(p.max_mass > 0.0 && p.max_mass < p.min_mass)
			p.max_mass = p.min_mass;
		return p;
	}

	//builds the minimum spanning tree (forest, if disconnected) via Kruskal's algorithm.
	//Returns accepted edges in ascending weight order.
	inline std::vector<Edge> BuildMST(size_t m, std::vector<Edge> edges)
	{
		std::stable_sort(edges.begin(), edges.end(),
			[](const Edge &a, const Edge &b) { return a.weight < b.weight; });

		std::vector<size_t> parent(m);
		std::vector<size_t> rank(m, 0);
		for(size_t i = 0; i < m; i++)
			parent[i] = i;

		auto find = [&](size_t x) -> size_t
			{
				while(parent[x] != x)
				{
					parent[x] = parent[parent[x]];
					x = parent[x];
				}
				return x;
			};

		std::vector<Edge> mst;
		for(const Edge &e : edges)
		{
			size_t ra = find(e.u);
			size_t rb = find(e.v);
			if(ra == rb)
				continue;
			mst.push_back(e);
			if(rank[ra] < rank[rb])
				std::swap(ra, rb);
			parent[rb] = ra;
			if(rank[ra] == rank[rb])
				rank[ra]++;
		}
		return mst;
	}

	//Summed point weight of a node (point if < m, else internal subtree)
	template<typename WeightFn>
	inline double NodeMass(size_t node, size_t m, const WeightFn &weight_func,
		const std::vector<SingleLinkageNode> &nodes)
	{
		return (node < m ? weight_func(node) : nodes[node - m].mass);
	}

	//Number of points under a node.  Not weight-dependent, so not templated.
	inline size_t NodeCount(size_t node, size_t m, const std::vector<SingleLinkageNode> &nodes)
	{
		return (node < m ? 1 : nodes[node - m].count);
	}

	//Both size measures at once, so the two searches through `nodes` collapse into one.
	template<typename WeightFn>
	inline void NodeSize(size_t node, size_t m, const WeightFn &weight_func,
		const std::vector<SingleLinkageNode> &nodes, double &mass, size_t &count)
	{
		if(node < m)
		{
			mass = weight_func(node);
			count = 1;
		}
		else
		{
			mass = nodes[node - m].mass;
			count = nodes[node - m].count;
		}
	}

	//Builds the single-linkage dendrogram from the (ascending) MST edges.
	//Each accepted merge becomes node id m + k with summed mass and point count.
	//mst is by const reference: Cluster() must keep it alive for the maximum-size pass.
	template<typename WeightFn>
	inline std::vector<SingleLinkageNode> BuildSingleLinkageTree(size_t m,
		const std::vector<Edge> &mst, const WeightFn &weight_func)
	{
		std::vector<SingleLinkageNode> nodes;
		nodes.reserve(mst.size());

		std::vector<size_t> parent(m);
		for(size_t i = 0; i < m; i++)
			parent[i] = i;
		auto find = [&](size_t x) -> size_t
			{
				while(parent[x] != x)
				{
					parent[x] = parent[parent[x]];
					x = parent[x];
				}
				return x;
			};

		//top node id currently representing each component (indexed by point id)
		std::vector<size_t> comp_node(m);
		for(size_t i = 0; i < m; i++)
			comp_node[i] = i;

		for(const Edge &e : mst)
		{
			size_t ra = find(e.u);
			size_t rb = find(e.v);
			size_t na = comp_node[ra];
			size_t nb = comp_node[rb];

			SingleLinkageNode node;
			node.leftChildId = na;
			node.rightChildId = nb;
			node.weight = e.weight;
			node.mass = NodeMass(na, m, weight_func, nodes) + NodeMass(nb, m, weight_func, nodes);
			node.count = NodeCount(na, m, nodes) + NodeCount(nb, m, nodes);
			size_t new_id = m + nodes.size();
			nodes.push_back(node);

			parent[rb] = ra;
			comp_node[ra] = new_id;
		}
		return nodes;
	}

	//Appends every leaf point id under node to out.  stack is a caller-owned scratch
	//buffer, reused across calls and cleared on entry, to avoid a per-call allocation.
	inline void CollectLeaves(size_t node, size_t m, const std::vector<SingleLinkageNode> &nodes,
		std::vector<size_t> &out, std::vector<size_t> &stack)
	{
		stack.clear();
		stack.push_back(node);
		while(!stack.empty())
		{
			size_t n = stack.back();
			stack.pop_back();
			if(n < m)
			{
				out.push_back(n);
				continue;
			}
			const SingleLinkageNode &sn = nodes[n - m];
			stack.push_back(sn.leftChildId);
			stack.push_back(sn.rightChildId);
		}
	}

	//Condenses the dendrogram against the MINIMUM bounds only.  Small branches fall out
	//as noise, balanced splits create child clusters, a single big branch continues the
	//parent cluster.
	//
	//Because both bounds are monotone under subtree inclusion (a child's leaf set is a
	//subset of its parent's, so its count and mass are both <=), the num_big == 0/1/2
	//classification below remains sound with the conjunctive predicate.
	//
	//nodes is taken by value: a moved-in single-linkage tree is consumed and freed when
	//this returns.
	template<typename WeightFn>
	inline std::vector<CondensedEdge> CondenseTree(size_t m, std::vector<SingleLinkageNode> nodes,
		const WeightFn &weight_func, const SizePolicy &policy)
	{
		std::vector<CondensedEdge> result;
		if(nodes.empty())
			return result;

		//largest finite lambda, used in place of "leaves at infinity"
		double lambda_max = 0.0;
		for(const SingleLinkageNode &sn : nodes)
		{
			if(sn.weight > 0.0)
				lambda_max = std::max(lambda_max, 1.0 / sn.weight);
		}

		size_t total_nodes = m + nodes.size();
		std::vector<bool> is_child(total_nodes, false);
		for(const SingleLinkageNode &sn : nodes)
		{
			is_child[sn.leftChildId] = true;
			is_child[sn.rightChildId] = true;
		}

		size_t next_cluster_id = m;	//condensed cluster ids live above point ids
		//dendrogram node id -> the cluster id it belongs to, indexed by (node id - m)
		std::vector<size_t> node_cluster_id(nodes.size(), std::numeric_limits<size_t>::max());

		//seed the work list with the forest roots big enough to be clusters
		std::vector<size_t> pending_nodes;
		for(size_t k = 0; k < nodes.size(); k++)
		{
			size_t id = m + k;
			if(!is_child[id])	//a root of the forest (one connected component)
			{
				//a component only becomes a cluster if it meets BOTH lower bounds; smaller
				//components (e.g. scattered outliers) stay noise
				double mass;
				size_t count;
				NodeSize(id, m, weight_func, nodes, mass, count);
				if(policy.accepts_min(mass, count))
				{
					node_cluster_id[id - m] = next_cluster_id++;
					pending_nodes.push_back(id);
				}
			}
		}

		//leaves of a small branch falling out as noise
		std::vector<size_t> leaf_buffer;

		//depth-first search stack for CollectLeaves
		std::vector<size_t> collect_stack;

		while(!pending_nodes.empty())
		{
			size_t id = pending_nodes.back();
			pending_nodes.pop_back();
			size_t cluster_id = node_cluster_id[id - m];
			const SingleLinkageNode &sn = nodes[id - m];
			double lambda = (sn.weight > 0.0) ? 1.0 / sn.weight : lambda_max;

			size_t children[2] = { sn.leftChildId, sn.rightChildId };
			double masses[2];
			size_t counts[2];
			bool is_big[2];
			for(int c = 0; c < 2; c++)
			{
				NodeSize(children[c], m, weight_func, nodes, masses[c], counts[c]);
				//a branch is big only if it clears BOTH lower bounds
				is_big[c] = policy.accepts_min(masses[c], counts[c]);
			}

			int num_big = (is_big[0] ? 1 : 0) + (is_big[1] ? 1 : 0);

			for(int c = 0; c < 2; c++)
			{
				size_t child = children[c];

				if(!is_big[c])
				{
					//small branch handling (leaf or small cluster or noise)
					leaf_buffer.clear();
					CollectLeaves(child, m, nodes, leaf_buffer, collect_stack);
					for(size_t p : leaf_buffer)
						result.push_back(CondensedEdge{ cluster_id, p, lambda, weight_func(p), 1 });
				}
				else if(num_big == 2)
				{
					//genuine split: both sides are big enough to be their own clusters
					size_t child_cluster_id = next_cluster_id++;
					result.push_back(CondensedEdge{ cluster_id, child_cluster_id, lambda,
						masses[c], counts[c] });
					if(child >= m)
					{
						node_cluster_id[child - m] = child_cluster_id;
						pending_nodes.push_back(child);
					}
					else	//a single point that is itself a cluster
						result.push_back(CondensedEdge{ child_cluster_id, child, lambda_max,
							weight_func(child), 1 });
				}
				else
				{
					//only one side is big enough: the current cluster continues into it.
					//A big leaf clears the bounds on its own merits (it has enough mass and,
					//if min_cases == 1, enough cases), so it joins the current cluster.
					if(child >= m)
					{
						node_cluster_id[child - m] = cluster_id;
						pending_nodes.push_back(child);
					}
					else
						result.push_back(CondensedEdge{ cluster_id, child, lambda_max,
							weight_func(child), 1 });
				}
			}
		}
		return result;
	}

	//Birth lambda for every cluster id in the condensed tree, indexed by (cluster id - m).
	inline std::vector<double> ClusterBirthLambdas(size_t m, const std::vector<CondensedEdge> &condensed)
	{
		size_t count = 0;
		for(const CondensedEdge &e : condensed)
		{
			count = std::max(count, e.parentId - m + 1);
			if(e.childId >= m)
				count = std::max(count, e.childId - m + 1);
		}

		std::vector<double> birth(count, 0.0);
		for(const CondensedEdge &e : condensed)
		{
			if(e.childId >= m)
				birth[e.childId - m] = e.lambda;
		}
		return birth;
	}

	//Excess-of-mass stability of each cluster, indexed by (cluster id - m).
	inline std::vector<double> ComputeStabilities(size_t m,
		const std::vector<CondensedEdge> &condensed, const std::vector<double> &birth)
	{
		std::vector<double> stability(birth.size(), 0.0);
		for(const CondensedEdge &e : condensed)
			stability[e.parentId - m] += e.childMass * (e.lambda - birth[e.parentId - m]);
		return stability;
	}

	//Excess-of-mass cluster selection.  Returns a per-cluster keep flag indexed by
	//(cluster id - m).  A lone whole-component root is never selected.
	inline std::vector<char> SelectClusters(size_t m,
		const std::vector<CondensedEdge> &condensed,
		std::vector<double> stability,
		std::vector<double> birth)
	{
		size_t count = birth.size();
		constexpr size_t no_parent = std::numeric_limits<size_t>::max();

		std::vector<size_t> cluster_parent(count, no_parent);
		std::vector<std::vector<size_t>> children(count);
		for(const CondensedEdge &e : condensed)
		{
			if(e.childId >= m)
			{
				cluster_parent[e.childId - m] = e.parentId;
				children[e.parentId - m].push_back(e.childId);
			}
		}

		std::vector<size_t> order(count);
		for(size_t ci = 0; ci < count; ci++)
			order[ci] = m + ci;
		std::stable_sort(order.begin(), order.end(),
			[&](size_t a, size_t b) { return birth[a - m] > birth[b - m]; });

		std::vector<double> propagated(count, 0.0);
		std::vector<char> selected(count, 0);

		auto deselect_descendants = [&](size_t c)
			{
				std::vector<size_t> stack(children[c - m].begin(), children[c - m].end());
				while(!stack.empty())
				{
					size_t d = stack.back();
					stack.pop_back();
					selected[d - m] = 0;
					for(size_t g : children[d - m])
						stack.push_back(g);
				}
			};

		size_t num_roots = 0;
		for(size_t ci = 0; ci < count; ci++)
		{
			if(!(birth[ci] > 0.0))
				num_roots++;
		}

		for(size_t c : order)
		{
			double sum_child = 0.0;
			for(size_t ch : children[c - m])
				sum_child += propagated[ch - m];

			double own = stability[c - m];

			bool is_root = !(birth[c - m] > 0.0);
			bool selectable = !is_root || num_roots >= 2;

			if(selectable && own >= sum_child)
			{
				selected[c - m] = 1;
				deselect_descendants(c);
				propagated[c - m] = own;
			}
			else
				propagated[c - m] = sum_child;
		}
		return selected;
	}

	//Assigns a 1-based cluster id to each point: the nearest selected ancestor cluster of
	//the cluster it falls out of, or 0 (noise) if no ancestor is selected.
	inline std::vector<size_t> AssignClusterIds(size_t m,
		const std::vector<CondensedEdge> &condensed,
		const std::vector<char> &selected)
	{
		std::vector<size_t> cluster_ids(m, 0);
		size_t count = selected.size();

		std::vector<size_t> compact_id(count, 0);
		size_t next_compact = 1;
		bool any_selected = false;
		for(size_t ci = 0; ci < count; ci++)
		{
			if(selected[ci])
			{
				compact_id[ci] = next_compact++;
				any_selected = true;
			}
		}
		if(!any_selected)
			return cluster_ids;

		constexpr size_t no_parent = std::numeric_limits<size_t>::max();
		std::vector<size_t> cluster_parent(count, no_parent);
		for(const CondensedEdge &e : condensed)
		{
			if(e.childId >= m)
				cluster_parent[e.childId - m] = e.parentId;
		}

		for(const CondensedEdge &e : condensed)
		{
			if(e.childId >= m)	//sub-cluster edge, not a point
				continue;
			size_t p = e.childId;
			size_t c = e.parentId;
			while(true)
			{
				if(selected[c - m])
				{
					cluster_ids[p] = compact_id[c - m];
					break;
				}
				size_t parent = cluster_parent[c - m];
				if(parent == no_parent)
					break;	//reached a root with no selected ancestor -> noise
				c = parent;
			}
		}
		return cluster_ids;
	}

	//Re-partitions every label group that violates a MAXIMUM bound into connected pieces.
	//Groups that fit are not touched at all, so clusters below the cap are exactly what
	//the density model produced.
	//
	//The partition of an oversized group is capped Kruskal: its MST edges are considered
	//in ascending mutual-reachability order (mst is already sorted, so the per-group
	//buckets come out sorted for free) and a merge is rejected once the merged piece
	//would exceed max cases or max mass.  Every piece is therefore a connected clump
	//built from the group's densest links, and every cut falls on the group's weakest
	//links -- separating by lower density.  For a genuinely uniform group this
	//degenerates to roughly balanced contiguous slices, which is the right fallback.
	//
	//Pieces that then violate a MINIMUM bound are relabelled 0 (noise), which keeps the
	//invariant that every returned cluster satisfies all four bounds.  If that would
	//rather not happen, delete the min filter in the assignment loop below.
	inline void EnforceMaximums(std::vector<size_t> &cluster_ids, const std::vector<Edge> &mst,
		const std::vector<double> &point_mass, const SizePolicy &policy)
	{
		const size_t m = cluster_ids.size();
		if(m == 0 || !policy.has_max())
			return;

		size_t highest = 0;
		for(size_t l : cluster_ids)
			if(l > highest)
				highest = l;
		if(highest == 0)
			return;	//everything is noise

		const size_t nlabels = highest + 1;

		//per-label census
		std::vector<size_t> lcount(nlabels, 0);
		std::vector<double> lmass(nlabels, 0.0);
		for(size_t i = 0; i < m; i++)
		{
			size_t l = cluster_ids[i];
			if(l != 0)
			{
				lcount[l]++;
				lmass[l] += point_mass[i];
			}
		}

		std::vector<char> over(nlabels, 0);
		size_t n_over = 0;
		for(size_t l = 1; l < nlabels; l++)
		{
			over[l] = policy.exceeds_max(lmass[l], lcount[l]) ? 1 : 0;
			n_over += over[l];
		}
		if(n_over == 0)
			return;

		//CSR of member point ids, grouped by over-cap label
		std::vector<size_t> start(nlabels + 1, 0);
		size_t total = 0;
		for(size_t l = 1; l < nlabels; l++)
		{
			start[l] = total;
			total += over[l] ? lcount[l] : 0;
		}
		start[nlabels] = total;

		std::vector<size_t> members(total);
		{
			std::vector<size_t> cur(start);
			for(size_t i = 0; i < m; i++)
			{
				size_t l = cluster_ids[i];
				if(l != 0 && over[l])
					members[cur[l]++] = i;
			}
		}

		//CSR of MST edge indices, grouped by over-cap label.  Two linear passes over the
		//(already ascending) MST; each bucket is then sorted without re-sorting.
		std::vector<size_t> estart(nlabels + 1, 0);
		size_t etotal = 0;
		for(size_t l = 1; l < nlabels; l++)
		{
			estart[l] = etotal;
			if(over[l])
			{
				for(const Edge &e : mst)
				{
					size_t a = cluster_ids[e.u];
					if(a == l && a == cluster_ids[e.v])
						etotal++;
				}
			}
		}
		estart[nlabels] = etotal;

		std::vector<size_t> eidx(etotal);
		{
			std::vector<size_t> cur(estart);
			for(size_t k = 0; k < mst.size(); k++)
			{
				size_t a = cluster_ids[mst[k].u];
				if(a != 0 && a == cluster_ids[mst[k].v] && over[a])
					eidx[cur[a]++] = k;
			}
		}

		//point id -> index within its group's local reindexing
		std::vector<size_t> pos(m, std::numeric_limits<size_t>::max());

		std::vector<size_t> parent;
		std::vector<size_t> usize;
		std::vector<double> umass;

		size_t next_label = highest + 1;

		for(size_t l = 1; l < nlabels; l++)
		{
			if(!over[l])
				continue;

			size_t base = start[l];
			size_t len = start[l + 1] - base;
			if(len == 0)
				continue;

			for(size_t i = 0; i < len; i++)
				pos[members[base + i]] = i;

			parent.resize(len);
			usize.resize(len);
			umass.resize(len);
			for(size_t i = 0; i < len; i++)
			{
				parent[i] = i;
				usize[i] = 1;
				umass[i] = point_mass[members[base + i]];
			}

			auto find = [&](size_t x) -> size_t
				{
					while(parent[x] != x)
					{
						parent[x] = parent[parent[x]];
						x = parent[x];
					}
					return x;
				};

			//greedy capped agglomeration: keep the densest links, refuse any merge that
			//would push a piece past a maximum bound
			for(size_t k = estart[l]; k < estart[l + 1]; k++)
			{
				const Edge &e = mst[eidx[k]];
				size_t a = find(pos[e.u]);
				size_t b = find(pos[e.v]);
				if(a == b)
					continue;

				size_t nc = usize[a] + usize[b];
				double nm = umass[a] + umass[b];
				if(!policy.accepts_max(nm, nc))
					continue;

				if(usize[a] < usize[b])
					std::swap(a, b);
				parent[b] = a;
				usize[a] = nc;
				umass[a] = nm;
			}

			//assign each piece a label, applying the minimum bounds
			for(size_t i = 0; i < len; i++)
			{
				size_t r = find(i);
				size_t slot = members[base + i];
				cluster_ids[slot] = 0;	//provisional; resolved per root below
			}

			//one label per surviving root, in ascending local-index order
			std::vector<size_t> root_label(len, 0);
			std::vector<char> assigned(len, 0);
			for(size_t i = 0; i < len; i++)
			{
				size_t r = find(i);
				if(!assigned[r])
				{
					assigned[r] = 1;
					root_label[r] = policy.accepts_min(umass[r], usize[r]) ? next_label++ : 0;
				}
				cluster_ids[members[base + i]] = root_label[r];
			}
		}

		//compact the positive labels back to 1..K so the returned ids stay contiguous
		size_t top = 0;
		for(size_t l : cluster_ids)
			if(l > top)
				top = l;
		if(top == 0)
			return;

		std::vector<char> used(top + 1, 0);
		for(size_t l : cluster_ids)
			if(l != 0)
				used[l] = 1;

		std::vector<size_t> remap(top + 1, 0);
		size_t next_compact = 0;
		for(size_t l = 0; l <= top; l++)
			if(used[l])
				remap[l] = ++next_compact;

		for(size_t i = 0; i < m; i++)
			if(cluster_ids[i] != 0)
				cluster_ids[i] = remap[cluster_ids[i]];
	}

	//Clusters candidate edges and point weights to per-point cluster ids (0 = noise).
	//
	//min_cluster_cases / min_cluster_weight are lower bounds on a cluster (both optional;
	//pass 0 / 0.0 for "unconstrained").  max_cluster_cases / max_cluster_weight are upper
	//bounds; 0 / 0.0 means unbounded.  Oversized groups are re-partitioned by capped
	//Kruskal on their own MST edges, which yields connected clumps cut at the weakest
	//links.  Groups that fit the bounds are untouched.
	template<typename WeightFn>
	inline std::vector<size_t> Cluster(size_t m, std::vector<Edge> edges,
		const WeightFn &weight_func, size_t min_cluster_cases, double min_cluster_weight,
		size_t max_cluster_cases, double max_cluster_weight)
	{
		if(m == 0)
			return std::vector<size_t>();

		const SizePolicy policy = NormalizeSizePolicy(min_cluster_cases, min_cluster_weight,
			max_cluster_cases, max_cluster_weight);

		//the MST is retained: EnforceMaximums needs it, and it is already in ascending
		//weight order, so the per-group buckets need no further sorting
		std::vector<Edge> mst = BuildMST(m, std::move(edges));
		std::vector<SingleLinkageNode> slt = BuildSingleLinkageTree(m, mst, weight_func);
		std::vector<CondensedEdge> condensed = CondenseTree(m, std::move(slt), weight_func, policy);
		std::vector<double> birth = ClusterBirthLambdas(m, condensed);
		std::vector<double> stability = ComputeStabilities(m, condensed, birth);
		std::vector<char> selected = SelectClusters(m, condensed, std::move(stability), std::move(birth));
		std::vector<size_t> cluster_ids = AssignClusterIds(m, condensed, selected);

		if(policy.has_max())
		{
			std::vector<double> point_mass(m);
			for(size_t i = 0; i < m; i++)
				point_mass[i] = weight_func(i);
			EnforceMaximums(cluster_ids, mst, point_mass, policy);
		}

		return cluster_ids;
	}

	//convenience overload for callers that only constrain mass
	template<typename WeightFn>
	inline std::vector<size_t> Cluster(size_t m, std::vector<Edge> edges,
		const WeightFn &weight_func, double min_cluster_weight)
	{
		return Cluster(m, std::move(edges), weight_func, 0, min_cluster_weight, 0, 0.0);
	}
}
