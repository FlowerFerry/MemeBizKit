
#ifndef MMBKPP_STREAM_PACKAGE_PREPROC_HPP_INCLUDED
#define MMBKPP_STREAM_PACKAGE_PREPROC_HPP_INCLUDED

#include <cstdint>
#include <cstring>
#include <limits>
#include <utility>

#include <meme/string_memory.h>
#include <memepp/errc.hpp>
#include <memepp/string_view.hpp>

#include <megopp/err/err.h>
#include <memepp/buffer.hpp>
#include <memepp/buffer_view.hpp>
#include <memepp/variable_buffer.hpp>

#include "../chrono/passive_timer.hpp"

namespace mmbkpp {
namespace stream {

    struct package_preproc
    {
        typedef mgpp::err(recv_cb_t)(const memepp::buffer_view& _buf, package_preproc*, void* _userdata);
        typedef mgpp::err(calc_len_cb_t)(
            const memepp::buffer_view& _curr, 
            const memepp::buffer_view& _wait, size_t* _length, void* _userdata);
        typedef mgpp::err(chksum_succ_cb_t)(const memepp::buffer_view& _buf, void* _userdata);
        
        package_preproc(void* _userdata = nullptr):
            userdata_(_userdata),
            recv_cb_(nullptr),
            calc_len_cb_(nullptr),
            chksum_succ_cb_(nullptr),
            min_limit_package_size_(0),
            max_limit_package_size_(SIZE_MAX),
            dropped_bytes_(0)
        {
            recv_wait_timer_.set_interval(3000);
            recv_wait_timer_.on([](chrono::passive_timer* _timer, void* _userdata) 
            {
                package_preproc* p = static_cast<package_preproc*>(_userdata);
                // TO_DO
                return true;
            }, this);
        }
        
        virtual mgpp::err raw_input(const memepp::buffer_view& _buf, mgu_timestamp_t _now);
        
        inline constexpr void set_recv_cb(recv_cb_t* _cb) noexcept
        {
            recv_cb_ = _cb;
        }

        inline constexpr void set_calc_len_cb(calc_len_cb_t* _cb) noexcept
        {
            calc_len_cb_ = _cb;
        }

        inline constexpr void set_checksum_succ_cb(chksum_succ_cb_t* _cb) noexcept
        {
            chksum_succ_cb_ = _cb;
        }

        inline constexpr void set_min_limit_package_size(size_t _size) noexcept
        {
            min_limit_package_size_ = _size;
        }

        inline constexpr void set_max_limit_package_size(size_t _size) noexcept
        {
            max_limit_package_size_ = _size;
        }
        
        inline constexpr void set_userdata(void* _userdata) noexcept
        {
            userdata_ = _userdata;
        }
        
        inline void set_head_match(const memepp::buffer_view& _buf) noexcept
        {
            head_match_ = _buf.to_buffer();
        }

        inline void set_wait_timeout(int _ms) noexcept
        {
            recv_wait_timer_.set_interval(_ms);
        }

        inline constexpr size_t min_limit_package_size() const noexcept
        {
            return min_limit_package_size_;
        }

        inline constexpr size_t max_limit_package_size() const noexcept
        {
            return max_limit_package_size_;
        }
        
        //! Bytes discarded because they could never start a frame: junk in
        //! front of a head, or a head that never matched. Cumulative over the
        //! lifetime; clear_recv_cache() does not reset it.
        inline uint64_t dropped_bytes() const noexcept
        {
            return dropped_bytes_;
        }

        inline void clear_recv_cache() noexcept
        {
            waiting_.clear();
            recv_curr_cache_.clear();
        }

        mmint_t   poll_check(mgu_timestamp_t _now) const;
        //! Drains one pending frame from waiting_. Returns the first
        //! error reported while parsing it (length, checksum or recv callback);
        //! a rejected frame is consumed, while buffered bytes that could not
        //! even be sized are kept for a retry or clear_recv_cache().
        mgpp::err poll(mgu_timestamp_t _now);

    private:

        //! Parses one frame out of `_buf`, continuing the prefix already held
        //! in recv_curr_cache_.
        //! `*_offset` on return:
        //!   ok    - how many leading bytes of `_buf` were consumed;
        //!   AGAIN - how many leading bytes of `_buf` were consumed into the
        //!           prefix or dropped as junk (junk is counted in
        //!           dropped_bytes_); the rest of `_buf` was not touched;
        //!   0     - with AGAIN: nothing could be consumed, `_buf` ends in a
        //!           truncated head and the caller has to keep it for later.
        inline mgpp::err raw_input_part(
            const memepp::buffer_view& _buf, mgu_timestamp_t _now, mmint_t* _offset);

        void* userdata_;
        recv_cb_t* recv_cb_;
        calc_len_cb_t* calc_len_cb_;
        chksum_succ_cb_t* chksum_succ_cb_;
        chrono::passive_timer recv_wait_timer_;
        memepp::buffer head_match_;
        size_t min_limit_package_size_;
        size_t max_limit_package_size_;
        // Pending bytes must stay contiguous for the callbacks. Keep short
        // tails inline. Reuse the consumed prefix before an append
        // would touch a fresh block of otherwise unused capacity.
        class waiting_bytes
        {
            struct external {
                uint8_t* data;
                size_t capacity;
                size_t end;
            };
            struct local {
                uint8_t data[sizeof(external) - 1];
                uint8_t size;
            };
            union storage {
                local small;
                external large;
            } bytes_;

            // Counts fit in a nonnegative mmint_t. A nonempty heap buffer
            // can never start at the maximum representable byte count.
            static constexpr size_t inline_tag = (std::numeric_limits<mmint_t>::max)();
            size_t begin_ : std::numeric_limits<mmint_t>::digits;
            bool is_local() const noexcept { return begin_ == inline_tag; }

            static int error(int code)
            {
                memepp::set_errc(code);
#if !MMOPT__EXCEPTION_DISABLED
                memepp::throw_errc(code);
#endif
                return code;
            }

            // Match variable_buffer's growth and word rounding for normal
            // appends. Assignment only needs the unread bytes. Split the
            // calculation to avoid overflow, including on 32-bit platforms.
            static size_t capacity_for(size_t old, size_t need, bool grow) noexcept
            {
                const auto expand = [](size_t n) {
                    return (n / 1000) * 1667 + (n % 1000) * 1667 / 1000;
                };
                size_t capacity = need;
                if (grow) {
                    capacity = expand(old);
                    if (capacity < need)
                        capacity = expand(need);
                    if (capacity > inline_tag)
                        capacity = need;
                }
                return capacity | (sizeof(size_t) - 1);
            }

            void release() noexcept
            {
                if (!is_local()) {
                    mmmem_free(bytes_.large.data);
                    bytes_.small = {};
                    begin_ = inline_tag;
                }
            }

        public:
            // Reuse the unused sign bit to preserve the per-parser footprint.
            size_t head_matched : 1;

            waiting_bytes() noexcept : bytes_{local{}}, begin_(inline_tag), head_matched(false) {}
            ~waiting_bytes() { release(); }

            waiting_bytes(const waiting_bytes& other) : waiting_bytes()
            {
                append(other.data(), other.size());
                head_matched = other.head_matched;
            }

            waiting_bytes& operator=(const waiting_bytes& other)
            {
                if (this != &other) {
                    release();
                    clear();
                    append(other.data(), other.size(), false);
                    head_matched = other.head_matched;
                }
                return *this;
            }

            waiting_bytes(waiting_bytes&& other) noexcept : waiting_bytes()
            {
                *this = std::move(other);
            }

            waiting_bytes& operator=(waiting_bytes&& other) noexcept
            {
                std::swap(bytes_, other.bytes_);
                const auto old_begin = begin_;
                const auto old_match = head_matched;
                begin_ = other.begin_;
                head_matched = other.head_matched;
                other.begin_ = old_begin;
                other.head_matched = old_match;
                return *this;
            }

            const uint8_t* data() const noexcept
            {
                return is_local() ? bytes_.small.data : bytes_.large.data + begin_;
            }

            mmint_t size() const noexcept
            {
                return is_local() ? bytes_.small.size : bytes_.large.end - begin_;
            }

            bool empty() const noexcept { return size() == 0; }

            void clear() noexcept
            {
                if (is_local()) {
                    bytes_.small.size = 0;
                    bytes_.small.data[0] = 0;
                } else {
                    bytes_.large.end = begin_ = 0;
                    bytes_.large.data[0] = 0;
                }
            }

            void consume(mmint_t count) noexcept
            {
                // A callback may have cleared the cache during delivery.
                if (count >= size()) {
                    clear();
                } else if (is_local()) {
                    auto& s = bytes_.small;
                    s.size -= static_cast<uint8_t>(count);
                    std::memmove(s.data, s.data + count, s.size + 1);
                } else {
                    begin_ += count;
                }
            }

            int append(const uint8_t* src, mmint_t count, bool grow = true)
            {
                memepp::set_errc(0);
                const size_t used = size();
                if (count < 0 || size_t(count) > inline_tag - used)
                    return error(MGEC__2BIG);
                const size_t need = used + count;
                const bool local = is_local();
                const size_t capacity = local ? memepp::variable_buffer{}.capacity()
                                              : bytes_.large.capacity;
                if (local && need <= capacity && need < sizeof(bytes_.small.data)) {
                    std::memcpy(bytes_.small.data + used, src, count);
                    bytes_.small.size = static_cast<uint8_t>(need);
                    bytes_.small.data[need] = 0;
                    return 0;
                }

                if (local || need > capacity) {
                    // Check the actual view limit on growth. Subsequent
                    // appends within this capacity always fit a view.
                    const size_t limit = MemeString_maxByteSize(
                        memepp::to_pointer(memepp::string_view{"", 0}.native_handle()));
                    if (need > limit)
                        return error(MGEC__2BIG);
                    const size_t target = capacity_for(capacity, need, grow);
                    const size_t next = target < limit ? target : limit;
                    auto* block = static_cast<uint8_t*>(local
                        ? mmmem_malloc(next + 1) : mmmem_realloc(bytes_.large.data, next + 1));
                    if (!block)
                        return error(MGEC__NOMEM);
                    if (local)
                        std::memcpy(block, bytes_.small.data, used);
                    else if (begin_)
                        std::memmove(block, block + begin_, used);
                    bytes_.large = {block, next, used};
                    begin_ = 0;
                } else if (begin_) {
                    // Walking the entire spare capacity faults in cold pages
                    // even at constant queue depth. Keep the new terminator in
                    // the last touched 4 KiB block, or compact before appending.
                    constexpr size_t block_size = 4096;
                    const auto& b = bytes_.large;
                    const size_t tail = reinterpret_cast<uintptr_t>(b.data + b.end) % block_size;
                    if (size_t(count) > capacity - b.end || size_t(count) >= block_size - tail) {
                        std::memmove(b.data, data(), used);
                        begin_ = 0;
                        bytes_.large.end = used;
                    }
                }

                auto& b = bytes_.large;
                std::memcpy(b.data + b.end, src, count);
                b.end += count;
                b.data[b.end] = 0;
                return 0;
            }
        } waiting_;
        static_assert(sizeof(waiting_bytes) <= sizeof(memepp::variable_buffer) + sizeof(size_t),
            "pending storage must fit the original per-parser budget");
        memepp::variable_buffer recv_curr_cache_;
        uint64_t dropped_bytes_;
    };

    inline mgpp::err package_preproc::raw_input(const memepp::buffer_view& _buf, mgu_timestamp_t _now)
    {
        // The three callbacks below are invoked without further checks, so a
        // missing one would jump through a null pointer. Validate once per
        // call instead of at every call site; a configured instance pays four
        // predictable comparisons per call and nothing inside the scan loops.
        if (recv_cb_ == nullptr || calc_len_cb_ == nullptr || chksum_succ_cb_ == nullptr)
            return mgpp::err{ MGEC__INVAL, "package_preproc callback not set" };

        if (min_limit_package_size_ > max_limit_package_size_)
            return mgpp::err{ MGEC__INVAL, "package_preproc min_limit exceeds max_limit" };

        memepp::buffer_view pending = _buf;   // a view copy, not a data copy

        // 1) Expose only unread bytes. Keep the original input view alive
        // across callbacks, even if the caller changes it during delivery.
        while (!waiting_.empty())
        {
            mmint_t offset = 0;
            auto err = raw_input_part({waiting_.data(), waiting_.size()}, _now, &offset);

            // Includes discarded junk and rejected frames. A length error
            // with no progress leaves the same bytes available for retry.
            if (offset > 0)
                waiting_.consume(offset);

            if (err.ok())
                return pending.empty() ? 0 : waiting_.append(pending.data(), pending.size());
            if (err != mgpp::make_err_cond(MGEC__AGAIN, mgpp::get_genrc_err_cat()))
                return err;
            if (offset > 0)
                continue;

            // Truncated head at the end of the pending data: join once.
            if (pending.empty())
                return 0;
            if (auto ec = waiting_.append(pending.data(), pending.size()))
                return ec;
            pending = memepp::buffer_view{};
        }

        // 2) Nothing pending: parse the caller's buffer in place. Junk between
        //    frames is skipped by moving the view, so nothing is copied here.
        const mmint_t total = mmint_t(pending.size());
        for (mmint_t pos = 0; pos < total; )
        {
            const mmint_t remaining = total - pos;

            mmint_t offset = 0;
            // Reuse a borrowed entry view on the common path. For owned
            // inputs, preserve the borrowed view seen by the callbacks.
            auto err = pos == 0 && pending.storage_type() == memepp::buffer_storage_t::view_unsafe
                ? raw_input_part(pending, _now, &offset)
                : raw_input_part({pending.data() + pos, remaining}, _now, &offset);

            if (err && err != mgpp::make_err_cond(MGEC__AGAIN, mgpp::get_genrc_err_cat()))
                return err;

            if (err.ok())
            {
                if (offset < remaining)
                    return waiting_.append(pending.data() + pos + offset, remaining - offset);
                return 0;
            }

            // AGAIN: the leading `offset` bytes of the input were consumed (moved
            // into the prefix or dropped and counted); skip them and re-parse
            // the tail without copying.
            if (offset > 0)
            {
                pos += offset;
                continue;
            }

            // Truncated head at the tail: keep it for the next call.
            return waiting_.append(pending.data() + pos, remaining);
        }
        return 0;
    }

    inline mgpp::err package_preproc::raw_input_part(
        const memepp::buffer_view& _buf, mgu_timestamp_t _now, mmint_t* _offset)
    {
        *_offset = 0;
        if (recv_curr_cache_.empty()) {
            const mmint_t size = _buf.size();
            if (size < mmint_t(min_limit_package_size()))
            {
                waiting_.head_matched = false;
                recv_curr_cache_.append(_buf);
                *_offset = size;
                if (!recv_wait_timer_.is_start())
                    recv_wait_timer_.start_once(_now);
                return 0;
            }
            
            if (!head_match_.empty()) {

                mmint_t index = 0;
                for (; index < size; ++index)
                {
                    if (_buf.at(index) == head_match_.at(0))
                    {
                        if (index + head_match_.size() > size)
                        {
                            // Bytes before the candidate can never start a frame.
                            dropped_bytes_ += uint64_t(index);
                            *_offset = index;
                            return MGEC__AGAIN;
                        }
                        else
                        {
                            if (memcmp(_buf.data() + index, 
                                head_match_.data(), head_match_.size()) == 0)
                            {
                                if (index > 0) {
                                    dropped_bytes_ += uint64_t(index);
                                    *_offset = index;
                                    return MGEC__AGAIN;
                                }
                                break;
                            }
                        }
                    }
                }
                if (index == size)
                {
                    dropped_bytes_ += uint64_t(index);
                    *_offset = index;
                    return MGEC__AGAIN;
                }
                waiting_.head_matched = true;
            }
            
            mgpp::err err;
            size_t calc_len = 0;
            err = calc_len_cb_(_buf, {}, &calc_len, userdata_);
            if (err)
                return err;

            if (calc_len > max_limit_package_size())
                return MGEC__PROTO;

            if (size < mmint_t(calc_len)) {
                recv_curr_cache_.append(_buf);
                *_offset = size;
                if (!recv_wait_timer_.is_start())
                    recv_wait_timer_.start_once(_now);
                return 0;
            }
            
            // The input is already a borrowed view. Slice only when
            // there are trailing bytes beyond this frame.
            const auto deliver = [this](const memepp::buffer_view& frame) {
                auto status = chksum_succ_cb_(frame, userdata_);
                if (status)
                    return status;
                status = recv_cb_(frame, this, userdata_);
                if (recv_wait_timer_.is_start())
                    recv_wait_timer_.cancel();
                return status;
            };
            *_offset = calc_len;
            if (size == mmint_t(calc_len))
                return deliver(_buf);
            return deliver({_buf.data(), mmint_t(calc_len)});
        }
        else {
            // Bytes already collected for the current frame live in
            // recv_curr_cache_; _buf carries the newly arrived bytes. Until the
            // head is matched the two are one byte sequence: matching the
            // cached prefix alone leaves a truncated head there forever.
            // Bytes taken from _buf are reported through *_offset.
            const auto n_data = _buf.data();
            const mmint_t n_size = _buf.size();
            mmint_t consumed = 0;

            if (!head_match_.empty() && !waiting_.head_matched)
            {
                const mmint_t p_size = recv_curr_cache_.size();
                const mmint_t h_size = head_match_.size();
                const mmint_t total = p_size + n_size;

                auto byte_at = [&](mmint_t _i) -> unsigned char
                {
                    if (_i < p_size)
                        return static_cast<unsigned char>(recv_curr_cache_.at(_i));
                    return static_cast<unsigned char>(n_data[_i - p_size]);
                };

                mmint_t index = 0;
                bool matched = false;
                bool truncated = false;
                for (; index < total; ++index)
                {
                    if (byte_at(index) != static_cast<unsigned char>(head_match_.at(0)))
                        continue;

                    if (index + h_size > total)
                    {
                        truncated = true;
                        break;
                    }

                    bool equal = true;
                    for (mmint_t k = 0; k < h_size; ++k)
                    {
                        if (byte_at(index + k) != static_cast<unsigned char>(head_match_.at(k)))
                        {
                            equal = false;
                            break;
                        }
                    }
                    if (equal)
                    {
                        matched = true;
                        break;
                    }
                }

                if (!matched && !truncated)
                {
                    // No position left can start the head: all junk.
                    dropped_bytes_ += uint64_t(p_size);
                    dropped_bytes_ += uint64_t(n_size);
                    recv_curr_cache_.clear();
                    *_offset = n_size;
                    return MGEC__AGAIN;
                }

                // Bytes in front of the accepted (or candidate) head are junk.
                const mmint_t junk_p = (index < p_size) ? index : p_size;
                const mmint_t junk_n = (index > p_size) ? (index - p_size) : 0;
                if (junk_p > 0)
                {
                    dropped_bytes_ += uint64_t(junk_p);
                    recv_curr_cache_.remove(0, junk_p);
                }
                if (junk_n > 0)
                {
                    dropped_bytes_ += uint64_t(junk_n);
                    consumed = junk_n;
                }

                if (!matched)
                {
                    // Truncated candidate head: keep the bytes the new chunk
                    // carries together with the prefix so a later call can
                    // finish the match.
                    const mmint_t take = n_size - consumed;
                    if (take > 0)
                    {
                        recv_curr_cache_.append(n_data + consumed, take);
                        consumed += take;
                    }
                    *_offset = consumed;
                    if (!recv_wait_timer_.is_start())
                        recv_wait_timer_.start_once(_now);
                    return MGEC__AGAIN;
                }

                // Append the part of the head still in the new bytes; the
                // prefix must end up starting with a complete head.
                const mmint_t have = (index < p_size) ? (p_size - index) : 0;
                const mmint_t need = h_size - have;
                if (need > 0)
                {
                    recv_curr_cache_.append(n_data + consumed, need);
                    consumed += need;
                }
                waiting_.head_matched = true;
            }

            const auto* tail = n_data + consumed;
            const mmint_t remaining = n_size - consumed;
            size_t calc_len = 0;
            auto err = consumed == 0
                ? calc_len_cb_(recv_curr_cache_, _buf, &calc_len, userdata_)
                : calc_len_cb_(recv_curr_cache_, {tail, remaining}, &calc_len, userdata_);
            if (err) {
                // Length unknown: keep the collected prefix and report how
                // much of _buf already went into it, so a buffered caller can
                // drop exactly those bytes; the rest stays for a retry.
                *_offset = consumed;
                return err;
            }

            if (calc_len > max_limit_package_size()) {
                *_offset = consumed;
                return MGEC__PROTO;
            }

            const auto diff = mmint_t(calc_len) - recv_curr_cache_.size();
            if (diff > remaining) {
                if (remaining > 0)
                    recv_curr_cache_.append(tail, remaining);
                *_offset = n_size;
                if (!recv_wait_timer_.is_start())
                    recv_wait_timer_.start_once(_now);
                return 0;
            }

            if (diff > 0)
                recv_curr_cache_.append(tail, diff);

            err = chksum_succ_cb_(
                memepp::buffer_view{ recv_curr_cache_.data(), mmint_t(calc_len) }, userdata_);
            if (err) {
                // The frame is complete but invalid: consume it so the same
                // bytes are not checked again, and report the error.
                recv_curr_cache_.clear();
                *_offset = consumed + diff;
                if (recv_wait_timer_.is_start())
                    recv_wait_timer_.cancel();
                return err;
            }

            err = recv_cb_(recv_curr_cache_, this, userdata_);
            recv_curr_cache_.clear();
            *_offset = consumed + diff;
            if (recv_wait_timer_.is_start())
                recv_wait_timer_.cancel();
            return err;
        }
        return 0;
    }
    
    inline mmint_t package_preproc::poll_check(mgu_timestamp_t _now) const
    {
        // auto iv = recv_wait_timer_.due_in(_now);
        auto iv = 0;
        if (!iv)
            return 0;
        if (!waiting_.empty())
            return 0;
        return mmint_t(iv);
    }

    inline mgpp::err package_preproc::poll(mgu_timestamp_t _now)
    {
        mgpp::err err;
        if (!waiting_.empty())
            err = raw_input({}, _now);

        recv_wait_timer_.timing(_now);
        return err;
    }

};
};

#endif // !MMBKPP_STREAM_PACKAGE_PREPROC_HPP_INCLUDED
