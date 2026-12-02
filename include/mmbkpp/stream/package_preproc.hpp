
#ifndef MMBKPP_STREAM_PACKAGE_PREPROC_HPP_INCLUDED
#define MMBKPP_STREAM_PACKAGE_PREPROC_HPP_INCLUDED

#include <cstdint>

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
            head_matched_(false),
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
            recv_wait_cache_.clear();
            recv_curr_cache_.clear();
        }

        mmint_t   poll_check(mgu_timestamp_t _now) const;
        mgpp::err poll(mgu_timestamp_t _now);

    private:

        //! Parses one frame out of `_buf`.
        //! `*_offset` on return:
        //!   ok    - how many leading bytes of `_buf` were consumed;
        //!   AGAIN - how many leading bytes of `_buf` can never start a frame
        //!           (already counted in dropped_bytes_); 0 means `_buf` ends
        //!           in a truncated head and the caller has to wait for more.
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
        memepp::variable_buffer recv_wait_cache_;
        memepp::variable_buffer recv_curr_cache_;
        bool head_matched_;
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

        // 1) Continue with the bytes that are still pending. The new bytes are
        //    joined to them only when the pending data ends in a truncated head;
        //    that is the single copy here, and only when a frame really does
        //    straddle two calls.
        if (!recv_wait_cache_.empty())
        {
            for (;;)
            {
                mmint_t offset = 0;
                auto err = raw_input_part(recv_wait_cache_, _now, &offset);

                if (err && err != mgpp::make_err_cond(MGEC__AGAIN, mgpp::get_genrc_err_cat()))
                    return err;

                if (err.ok())
                {
                    if (offset > 0)
                        recv_wait_cache_.remove(0, offset);
                    if (!pending.empty())
                        recv_wait_cache_.append(pending.data(), pending.size());
                    return 0;
                }

                // AGAIN: the leading `offset` bytes can never start a frame and
                // were counted by raw_input_part; drop them and look again.
                if (offset > 0)
                {
                    const mmint_t drop = (offset < recv_wait_cache_.size())
                                       ? offset
                                       : recv_wait_cache_.size();
                    recv_wait_cache_.remove(0, drop);
                    if (recv_wait_cache_.empty())
                        break;               // parse the new bytes in place below
                    continue;
                }

                // Truncated head at the end of the pending data: the rest of the
                // frame is in the new bytes, so join them once and retry.
                if (pending.empty())
                    return 0;

                recv_wait_cache_.append(pending.data(), pending.size());
                pending = memepp::buffer_view{};
            }
        }

        // 2) Nothing pending: parse the caller's buffer in place. Junk between
        //    frames is skipped by moving the view, so nothing is copied here.
        const mmint_t total = mmint_t(pending.size());
        for (mmint_t pos = 0; pos < total; )
        {
            const memepp::buffer_view rest{ pending.data() + pos, total - pos };

            mmint_t offset = 0;
            auto err = raw_input_part(rest, _now, &offset);

            if (err && err != mgpp::make_err_cond(MGEC__AGAIN, mgpp::get_genrc_err_cat()))
                return err;

            if (err.ok())
            {
                if (offset > 0 && offset < rest.size())
                    recv_wait_cache_.append(rest.data() + offset, rest.size() - offset);
                return 0;
            }

            // AGAIN: `offset` leading bytes of `rest` are junk (already counted);
            // skip them and re-parse the tail without copying.
            if (offset > 0)
            {
                pos += offset;
                continue;
            }

            // Truncated head at the tail: keep it for the next call.
            recv_wait_cache_.append(rest.data(), rest.size());
            return 0;
        }
        return 0;
    }

    inline mgpp::err package_preproc::raw_input_part(
        const memepp::buffer_view& _buf, mgu_timestamp_t _now, mmint_t* _offset)
    {
        *_offset = 0;
        if (recv_curr_cache_.empty()) {
            if (_buf.size() < mmint_t(min_limit_package_size()))
            {
                head_matched_ = false;
                recv_curr_cache_.append(_buf);
                *_offset = _buf.size();
                if (!recv_wait_timer_.is_start())
                    recv_wait_timer_.start_once(_now);
                return 0;
            }
            
            if (!head_match_.empty()) {

                mmint_t index = 0;
                for (; index < _buf.size(); ++index)
                {
                    if (_buf.at(index) == head_match_.at(0))
                    {
                        if (index + head_match_.size() > _buf.size())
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
                if (index == _buf.size()) 
                {
                    dropped_bytes_ += uint64_t(index);
                    *_offset = index;
                    return MGEC__AGAIN;
                }
                head_matched_ = true;
            }
            
            mgpp::err err;
            size_t calc_len = 0;
            err = calc_len_cb_(_buf, {}, &calc_len, userdata_);
            if (err)
                return err;

            if (calc_len > max_limit_package_size())
                return MGEC__PROTO;

            if (_buf.size() < mmint_t(calc_len)) {
                recv_curr_cache_.append(_buf);
                *_offset = _buf.size();
                if (!recv_wait_timer_.is_start())
                    recv_wait_timer_.start_once(_now);
                return 0;
            }
            
            err = chksum_succ_cb_(
                memepp::buffer_view{ _buf.data(), mmint_t(calc_len) }, userdata_);
            if (err) {
                *_offset = calc_len;
                return err;
            }

            recv_cb_(memepp::buffer_view{ _buf.data(), mmint_t(calc_len) }, this, userdata_);
            *_offset = calc_len;
            if (recv_wait_timer_.is_start())
                recv_wait_timer_.cancel();
            return 0;
        }
        else {
            if (!head_match_.empty() && !head_matched_) 
            {
                mmint_t index = 0;
                for (; index < recv_curr_cache_.size(); ++index)
                {
                    if (recv_curr_cache_.at(index) == head_match_.at(0))
                    {
                        if (index + head_match_.size() > recv_curr_cache_.size())
                        {
                            // The junk in front of the candidate lives inside the
                            // prefix, so it is dropped here. `index` is an index
                            // into recv_curr_cache_, not into the caller's buffer,
                            // so *_offset stays 0: nothing there is junk.
                            if (index > 0)
                            {
                                dropped_bytes_ += uint64_t(index);
                                recv_curr_cache_.remove(0, index);
                            }
                            *_offset = 0;
                            return MGEC__AGAIN;
                        }
                        else
                        {
                            if (memcmp(recv_curr_cache_.data() + index,
                                head_match_.data(), head_match_.size()) == 0)
                            {
                                if (index > 0) {
                                    recv_curr_cache_.remove(0, index);
                                }
                                break;
                            }
                        }
                    }
                }
                if (index == recv_curr_cache_.size())
                {
                    dropped_bytes_ += uint64_t(recv_curr_cache_.size());
                    recv_curr_cache_.clear();
                    *_offset = 0;
                    return MGEC__AGAIN;
                }

            }

            mgpp::err err;
            size_t calc_len = 0;
            err = calc_len_cb_(recv_curr_cache_, _buf, &calc_len, userdata_);
            if (err)
                return err;

            if (calc_len > max_limit_package_size())
                return MGEC__PROTO;

            if (recv_curr_cache_.size() + _buf.size() < mmint_t(calc_len)) {
                recv_curr_cache_.append(_buf);
                *_offset = _buf.size();
                if (!recv_wait_timer_.is_start())
                    recv_wait_timer_.start_once(_now);
                return 0;
            }

            auto diff = mmint_t(calc_len) - recv_curr_cache_.size();
            recv_curr_cache_.append(_buf.data(), diff);

            err = chksum_succ_cb_(
                memepp::buffer_view{ recv_curr_cache_.data(), mmint_t(calc_len) }, userdata_);
            if (err) {
                *_offset = diff;
                return err;
            }
                
            recv_cb_(recv_curr_cache_, this, userdata_);
            recv_curr_cache_.clear();
            *_offset = diff;
            if (recv_wait_timer_.is_start())
                recv_wait_timer_.cancel();
            return 0;
        }
        return 0;
    }
    
    inline mmint_t package_preproc::poll_check(mgu_timestamp_t _now) const
    {
        // auto iv = recv_wait_timer_.due_in(_now);
        auto iv = 0;
        if (!iv)
            return 0;
        if (!recv_wait_cache_.empty())
            return 0;
        return mmint_t(iv);
    }

    inline mgpp::err package_preproc::poll(mgu_timestamp_t _now)
    {
        if (!recv_wait_cache_.empty())
        {
            raw_input({}, _now);
        }
        
        recv_wait_timer_.timing(_now);
        return {};
    }

};
};

#endif // !MMBKPP_STREAM_PACKAGE_PREPROC_HPP_INCLUDED
