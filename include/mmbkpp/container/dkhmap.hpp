
#ifndef MMBKPP_CONTAINER_DKHMAP_HPP_INCLUDED
#define MMBKPP_CONTAINER_DKHMAP_HPP_INCLUDED

#include <megopp/util/scope_cleanup.h>
#include <memepp/string.hpp>
#include <memepp/hash/std/hash.hpp>

#include <functional>
#include <memory>
#include <unordered_set>
#include <unordered_map>
#include <utility>

namespace std {
    template<>
    struct hash<std::pair<memepp::string, memepp::string>>
    {
        size_t operator()(const std::pair<memepp::string, memepp::string>& key) const
        {
            return std::hash<memepp::string>()(key.first) ^ std::hash<memepp::string>()(key.second);
        }
    };
}

namespace mmbkpp {
namespace container {

    //! Generic hash for std::pair keys built from the std::hash of each member.
    //! Used by dkhmap for the primary map and the auxiliary key set by default.
    template<typename _FKty, typename _SKty>
    struct pair_hash
    {
        inline std::size_t operator()(const std::pair<_FKty, _SKty>& _key) const
        {
            const std::size_t h1 = std::hash<_FKty>()(_key.first);
            const std::size_t h2 = std::hash<_SKty>()(_key.second);
            return h1 ^ (h2 + 0x9e3779b9u + (h1 << 6) + (h1 >> 2));
        }
    };

    //! 这个类可以看作是一个“二级树形结构”，也就是常说的“嵌套 map”或“二级哈希表”结构，
    //! 只不过用 pair 作为主键，辅以 first-key 到所有 pair 的辅助索引。
    template<
        typename _FKty, 
        typename _SKty, 
        typename _Value,
        typename _MHash = pair_hash<_FKty, _SKty>,
        typename _FHash = std::hash<_FKty>,
        typename _MAlloc = std::allocator<std::pair<const std::pair<_FKty, _SKty>, _Value>>,
        typename _FAlloc = std::allocator<std::pair<const _FKty, std::unordered_set<std::pair<_FKty, _SKty>, pair_hash<_FKty, _SKty>>>>
    >
    class dkhmap 
    {
    public:
        using key_type = std::pair<_FKty, _SKty>;
        using key_set_type = std::unordered_set<key_type, _MHash>;
        using map_type = std::unordered_map<key_type, _Value, _MHash, std::equal_to<key_type>, _MAlloc>;
        // The auxiliary set stores key_type as well, so it must hash with _MHash.
        // _FAlloc is rebound to the actual fkm value_type because the set type
        // depends on _MHash and may differ from the default template argument.
        using fkm_alloc_type = typename std::allocator_traits<_FAlloc>::template rebind_alloc<std::pair<const _FKty, key_set_type>>;
        using fkm_type = std::unordered_map<_FKty, key_set_type, _FHash, std::equal_to<_FKty>, fkm_alloc_type>;
        using iterator = typename map_type::iterator;
        using const_iterator = typename map_type::const_iterator;

        inline bool empty() const noexcept
        {
            return maps_.empty();
        }

        inline size_t size() const noexcept
        {
            return maps_.size();
        }

        inline void clear() noexcept
        {
            maps_.clear();
            fkms_.clear();
        }

        inline bool contains(const key_type& _Keyval) const noexcept
        {
            return maps_.find(_Keyval) != maps_.end();
        }
        
        inline bool contains(const _FKty& _Fkey, const _SKty& _Skey) const noexcept
        {
            return contains({ _Fkey, _Skey });
        }

        inline iterator begin() noexcept
        {
            return maps_.begin();
        }

        inline const_iterator begin() const noexcept
        {
            return maps_.begin();
        }

        inline iterator end() noexcept
        {
            return maps_.end();
        }

        inline const_iterator end() const noexcept
        {
            return maps_.end();
        }

        inline iterator find(const key_type& _Keyval) noexcept
        {
            return maps_.find(_Keyval);
        }

        inline const_iterator find(const key_type& _Keyval) const noexcept
        {
            return maps_.find(_Keyval);
        }

        inline iterator erase(const key_type& _Keyval)
        {
            auto it = maps_.find(_Keyval);
            if (it != maps_.end()) {
                fkms_[_Keyval.first].erase(_Keyval);
                return maps_.erase(it);
            }
            return it;
        }

        inline iterator insert(const key_type& _Keyval, const _Value& _Val)
        {
            auto it = maps_.insert({ _Keyval, _Val });
            if (it.second) {
                auto cleanup = megopp::util::scope_cleanup__create(
                    [&] { maps_.erase(it.first); });
                fkms_[_Keyval.first].insert(_Keyval); 
                cleanup.cancel();
            }
            return it.first;
        }

        inline iterator insert(const _FKty& _Keyval1, const _SKty& _Keyval2, const _Value& _Val)
        {
            key_type keyval = { _Keyval1, _Keyval2 };
            auto it = maps_.insert({ keyval, _Val });
            if (it.second) {
                auto cleanup = megopp::util::scope_cleanup__create(
                    [&] { maps_.erase(it.first); });
                fkms_[_Keyval1].insert(keyval);
                cleanup.cancel();
            }
            return it.first;
        }

    private:
        map_type maps_;
        fkm_type fkms_;
    };

}
}

#endif // !MMBKPP_CONTAINER_DKHMAP_HPP_INCLUDED
