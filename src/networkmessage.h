// Copyright 2023 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.

#ifndef FS_NETWORKMESSAGE_H
#define FS_NETWORKMESSAGE_H

#include "const.h"

class Item;
struct Position;

class NetworkMessage
{
public:
	using MsgSize_t = uint16_t;
	// Headers:
	// 2 bytes for unencrypted message size
	// 4 bytes for checksum
	// 1 byte for padding message size
	static constexpr MsgSize_t INITIAL_BUFFER_POSITION = 7;
	enum
	{
		HEADER_LENGTH = 2
	};
	enum
	{
		CHECKSUM_LENGTH = 4
	};
	enum
	{
		XTEA_MULTIPLE = 8
	};
	enum
	{
		MAX_BODY_LENGTH = NETWORKMESSAGE_MAXSIZE - HEADER_LENGTH - CHECKSUM_LENGTH - XTEA_MULTIPLE
	};
	enum
	{
		MAX_PROTOCOL_BODY_LENGTH = MAX_BODY_LENGTH - 10
	};

	NetworkMessage() = default;

	void reset() { info = {}; }

	// simply read functions for incoming message
	uint8_t getByte()
	{
		if (!canRead(1)) {
			return 0;
		}

		return buffer[info.position++];
	}

	uint8_t getPreviousByte() { return buffer[--info.position]; }

	template <typename T>
	std::enable_if_t<std::is_trivially_copyable_v<T>, T> get() noexcept
	{
		static_assert(std::is_trivially_constructible_v<T>, "Destination type must be trivially constructible");

		if (!canRead(sizeof(T))) {
			return 0;
		}

		T value;
		std::memcpy(&value, buffer.data() + info.position, sizeof(T));
		info.position += sizeof(T);
		return value;
	}

	std::string getString(uint16_t stringLen = 0);
	Position getPosition();
	bool getBool();

	// skips count unknown/unused bytes in an incoming message
	void skipBytes(int16_t count) { info.position += count; }

	// simply write functions for outgoing message
	void addByte(uint8_t value)
	{
		if (!canAdd(1)) {
			return;
		}

		buffer[info.position++] = value;
		info.length++;
	}

	template <typename T>
	void add(T value)
	{
		if (!canAdd(sizeof(T))) {
			return;
		}

		std::memcpy(buffer.data() + info.position, &value, sizeof(T));
		info.position += sizeof(T);
		info.length += sizeof(T);
	}

	void addBytes(const char* bytes, size_t size);
	void addPaddingBytes(size_t n);

	void addString(std::string_view value);

	void addDouble(double value, uint8_t precision = 2);

	// write functions for complex types
	void addPosition(const Position& pos);
	void addItem(uint16_t id, uint8_t count);
	void addItem(const std::shared_ptr<const Item>& item);
	void addItemId(uint16_t itemId);
	void addBool(bool value);

	MsgSize_t getLength() const { return info.length; }

	bool isEmpty() const { return info.length == 0; }

	void setLength(MsgSize_t newLength)
	{
		buffer.ensure(static_cast<size_t>(newLength) + 16);
		info.length = newLength;
	}

	MsgSize_t getBufferPosition() const { return info.position; }

	MsgSize_t getRemainingBufferLength() const { return info.length - info.position; }

	uint16_t getLengthHeader() const { return static_cast<uint16_t>(buffer[0] | buffer[1] << 8); }

	bool isOverrun() const { return info.overrun; }

	uint8_t* getBuffer() { return &buffer[0]; }

	const uint8_t* getBuffer() const { return &buffer[0]; }

	uint8_t* getRemainingBuffer() { return &buffer[0] + info.position; }

	uint8_t* getBodyBuffer()
	{
		info.position = 2;
		return &buffer[HEADER_LENGTH];
	}

	void ensureCapacity(size_t needed) { buffer.ensure(needed); }

protected:
	struct TieredMsgBuffer
	{
		static constexpr size_t SMALL_CAP = 1024;
		static constexpr size_t MED_CAP = 8192;
		static constexpr size_t MAX_CAP = NETWORKMESSAGE_MAXSIZE;

		std::array<uint8_t, SMALL_CAP> inlineBuf;
		std::unique_ptr<uint8_t[]> heapBuf;
		size_t cap = SMALL_CAP;

		TieredMsgBuffer() noexcept {}
		TieredMsgBuffer(TieredMsgBuffer&& o) noexcept :
		    inlineBuf(o.inlineBuf), heapBuf(std::move(o.heapBuf)), cap(o.cap)
		{
			o.cap = SMALL_CAP;
		}
		TieredMsgBuffer& operator=(TieredMsgBuffer&& o) noexcept
		{
			if (this == &o) {
				return *this;
			}
			inlineBuf = o.inlineBuf;
			heapBuf = std::move(o.heapBuf);
			cap = o.cap;
			o.cap = SMALL_CAP;
			return *this;
		}
		TieredMsgBuffer(const TieredMsgBuffer& o) : cap(o.cap)
		{
			if (o.heapBuf) {
				heapBuf = std::make_unique_for_overwrite<uint8_t[]>(cap);
				std::copy_n(o.heapBuf.get(), cap, heapBuf.get());
			} else {
				inlineBuf = o.inlineBuf;
			}
		}
		TieredMsgBuffer& operator=(const TieredMsgBuffer& o)
		{
			if (this == &o) {
				return *this;
			}
			cap = o.cap;
			if (o.heapBuf) {
				heapBuf = std::make_unique_for_overwrite<uint8_t[]>(cap);
				std::copy_n(o.heapBuf.get(), cap, heapBuf.get());
			} else {
				heapBuf.reset();
				inlineBuf = o.inlineBuf;
			}
			return *this;
		}

		uint8_t* data() noexcept { return heapBuf ? heapBuf.get() : inlineBuf.data(); }
		const uint8_t* data() const noexcept { return heapBuf ? heapBuf.get() : inlineBuf.data(); }
		size_t size() const noexcept { return MAX_CAP; }
		uint8_t& operator[](size_t i) noexcept { return data()[i]; }
		const uint8_t& operator[](size_t i) const noexcept { return data()[i]; }

		void ensure(size_t needed)
		{
			if (needed <= cap || cap >= MAX_CAP) {
				return;
			}
			const size_t newCap = (needed <= MED_CAP) ? MED_CAP : MAX_CAP;
			auto next = std::make_unique_for_overwrite<uint8_t[]>(newCap);
			std::copy_n(data(), cap, next.get());
			heapBuf = std::move(next);
			cap = newCap;
		}
	};

	struct NetworkMessageInfo
	{
		MsgSize_t length = 0;
		MsgSize_t position = INITIAL_BUFFER_POSITION;
		bool overrun = false;
	};

	NetworkMessageInfo info;
	TieredMsgBuffer buffer;

private:
	bool canAdd(size_t size)
	{
		if ((size + info.position) >= MAX_BODY_LENGTH) {
			return false;
		}
		buffer.ensure(size + info.position + 16);
		return true;
	}

	bool canRead(int32_t size)
	{
		if ((info.position + size) > (info.length + 8) || size >= (NETWORKMESSAGE_MAXSIZE - info.position)) {
			info.overrun = true;
			return false;
		}
		return true;
	}
};

#endif // FS_NETWORKMESSAGE_H
