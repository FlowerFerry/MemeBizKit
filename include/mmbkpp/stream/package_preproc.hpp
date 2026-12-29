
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

        //! Parses one frame from the range, continuing the prefix already held
        //! in recv_curr_cache_.
        //! `*_offset` on return:
        //!   ok    - how many leading bytes of the range were consumed;
        //!   AGAIN - how many leading bytes were consumed into the
        //!           prefix or dropped as junk (junk is counted in
        //!           dropped_bytes_); the rest of the range was not touched;
        //!   0     - with AGAIN: nothing could be consumed, the range ends in a
        //!           truncated head and the caller has to keep it for later.
        inline mgpp::err raw_input_part(
            const uint8_t* data, mmint_t size, mgu_timestamp_t _now, mmint_t* _offset);

        void* userdata_;
        recv_cb_t* recv_cb_;
        calc_len_cb_t* calc_len_cb_;
        chksum_succ_cb_t* chksum_succ_cb_;
        chrono::passive_timer recv_wait_timer_;
        memepp::buffer head_match_;
        size_t min_limit_package_size_;
        size_t max_limit_package_size_;
        // A length callback can inspect the entire contiguous unread suffix.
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

            static constexpr size_t block_size = 4096;

            // If both ends lie late in their blocks, advance them together
            // until the first of the two reaches the next block boundary.
            // If capacity allows, this frees at least half a block for
            // appends without increasing the number of spanned blocks.
            static size_t placement(const uint8_t* data, size_t capacity, size_t need) noexcept
            {
                const size_t start = reinterpret_cast<uintptr_t>(data) % block_size;
                const size_t end = (start + need) % block_size;
                const size_t pad = block_size - (start < end ? start : end);
                return pad < block_size / 2 && pad <= capacity - need ? pad : 0;
            }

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
                    // No bytes are observable while empty. Do not touch a
                    // skipped first block just to write an unused zero.
                    bytes_.large.end = begin_ = 0;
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
                    const size_t pos = placement(block, next, need);
                    if (local)
                        std::memcpy(block + pos, bytes_.small.data, used);
                    else if (begin_ != pos)
                        std::memmove(block + pos, block + begin_, used);
                    bytes_.large = {block, next, pos + used};
                    begin_ = pos;
                } else if (!used || begin_) {
                    // Walking the entire spare capacity faults in cold pages
                    // even at constant queue depth. Keep the new terminator in
                    // the last touched 4 KiB block, or compact before appending.
                    const auto& b = bytes_.large;
                    const size_t tail = reinterpret_cast<uintptr_t>(b.data + b.end) % block_size;
                    if (!used || size_t(count) > capacity - b.end || size_t(count) >= block_size - tail) {
                        const auto pos = placement(b.data, capacity, need);
                        if (used && pos != begin_)
                            std::memmove(b.data + pos, data(), used);
                        begin_ = pos;
                        bytes_.large.end = pos + used;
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

        // Keep shared storage alive even if a callback resets the caller's
        // last view. Defer the data accessor until the bytes are needed.
        const memepp::buffer_view pending = _buf;
        mmint_t pos = 0;
        mmint_t size = pending.size();
        const auto current = [&]() { return pending.data() + pos; };

        // Process the older range first. Only the selected range advances.
        // A rejected buffered frame is consumed, but a length failure with
        // no progress keeps the original bytes for the next attempt.
        // Once direct parsing starts, a reentrant callback may queue
        // more frames. Those belong to a later poll, even on AGAIN.
        bool buffered = !waiting_.empty();
        for (;;)
        {
            if (!buffered && !size)
                return 0;
            mmint_t offset = 0;
            auto err = raw_input_part(buffered ? waiting_.data() : current(),
                                      buffered ? waiting_.size() : size, _now, &offset);
            if (buffered) {
                if (offset > 0)
                    waiting_.consume(offset);
            } else if (offset > 0) {
                pos += offset;
                size -= offset;
            }

            if (err.ok())
                return size ? waiting_.append(current(), size) : 0;
            if (err != mgpp::make_err_cond(MGEC__AGAIN, mgpp::get_genrc_err_cat()))
                return err;
            if (offset > 0) {
                buffered = buffered && !waiting_.empty();
                continue;
            }

            // A truncated head needs more bytes. Join once if the head
            // was buffered, otherwise keep the tail for the next call.
            if (!size)
                return 0;
            if (auto ec = waiting_.append(current(), size))
                return ec;
            if (!buffered)
                return 0;
            size = 0;
        }
    }

    inline mgpp::err package_preproc::raw_input_part(
        const uint8_t* data, mmint_t size, mgu_timestamp_t _now, mmint_t* _offset)
    {
        *_offset = 0;
        if (recv_curr_cache_.empty()) {
            if (size < mmint_t(min_limit_package_size()))
            {
                waiting_.head_matched = false;
                recv_curr_cache_.append(data, size);
                *_offset = size;
                if (!recv_wait_timer_.is_start())
                    recv_wait_timer_.start_once(_now);
                return 0;
            }
            
            if (!head_match_.empty()) {
                const auto* head = head_match_.data();
                const auto length = head_match_.size();
                memepp::set_errc(0);
                mmint_t index = 0;
                for (; index < size; ++index) {
                    if (data[index] == head[0] && (length > size - index ||
                            std::memcmp(data + index, head, length) == 0))
                        break;
                }
                // A possible truncated head must be retried, not skipped.
                if (index || length > size) {
                    dropped_bytes_ += uint64_t(index);
                    *_offset = index;
                    return MGEC__AGAIN;
                }
                waiting_.head_matched = true;
            }
            
            const memepp::buffer_view frame_data{data, size};
            size_t calc_len = 0;
            auto err = calc_len_cb_(frame_data, {}, &calc_len, userdata_);
            if (err)
                return err;

            if (calc_len > max_limit_package_size())
                return MGEC__PROTO;

            if (size < mmint_t(calc_len)) {
                recv_curr_cache_.append(data, size);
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
                return deliver(frame_data);
            return deliver({data, mmint_t(calc_len)});
        }
        else {
            // Bytes already collected for the current frame live in
            // recv_curr_cache_; data carries the newly arrived bytes. Until the
            // head is matched the two are one byte sequence: matching the
            // cached prefix alone leaves a truncated head there forever.
            // Bytes taken from data are reported through *_offset.
            mmint_t consumed = 0;

            if (!head_match_.empty() && !waiting_.head_matched)
            {
                const mmint_t p_size = recv_curr_cache_.size();
                const mmint_t h_size = head_match_.size();
                const size_t total = size_t(p_size) + size_t(size);
                const auto* prefix = recv_curr_cache_.data();
                const auto* head = head_match_.data();
                memepp::set_errc(0);

                auto byte_at = [&](size_t _i) -> unsigned char
                {
                    if (_i < size_t(p_size))
                        return prefix[_i];
                    return data[_i - p_size];
                };

                size_t index = 0;
                bool matched = false;
                bool truncated = false;
                for (; index < total; ++index)
                {
                    if (byte_at(index) != head[0])
                        continue;

                    if (size_t(h_size) > total - index)
                    {
                        truncated = true;
                        break;
                    }

                    bool equal = true;
                    for (mmint_t k = 0; k < h_size; ++k)
                    {
                        if (byte_at(index + k) != head[k])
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
                    dropped_bytes_ += uint64_t(size);
                    recv_curr_cache_.clear();
                    *_offset = size;
                    return MGEC__AGAIN;
                }

                // Bytes in front of the accepted (or candidate) head are junk.
                const mmint_t junk_p = index < size_t(p_size) ? mmint_t(index) : p_size;
                const mmint_t junk_n = mmint_t(index - junk_p);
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
                    const mmint_t take = size - consumed;
                    if (take > 0)
                    {
                        recv_curr_cache_.append(data + consumed, take);
                        consumed += take;
                    }
                    *_offset = consumed;
                    if (!recv_wait_timer_.is_start())
                        recv_wait_timer_.start_once(_now);
                    return MGEC__AGAIN;
                }

                // Append the part of the head still in the new bytes; the
                // prefix must end up starting with a complete head.
                const mmint_t have = p_size - junk_p;
                const mmint_t need = h_size - have;
                if (need > 0)
                {
                    recv_curr_cache_.append(data + consumed, need);
                    consumed += need;
                }
                waiting_.head_matched = true;
            }

            const auto* tail = data + consumed;
            const mmint_t remaining = size - consumed;
            size_t calc_len = 0;
            auto err = calc_len_cb_(recv_curr_cache_, {tail, remaining}, &calc_len, userdata_);
            if (err) {
                // Length unknown: keep the collected prefix and report how
                // much of the input already went into it, so a buffered caller can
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
                *_offset = size;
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
