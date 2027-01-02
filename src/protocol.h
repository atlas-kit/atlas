// Copyright 2023 The Forgotten Server Authors. All rights reserved.
// Use of this source code is governed by the GPL-2.0 License that can be found in the LICENSE file.

#ifndef FS_PROTOCOL_H
#define FS_PROTOCOL_H

#include "connection.h"
#include "xtea.h"

#include <zlib.h>

class Protocol : public std::enable_shared_from_this<Protocol>
{
public:
	explicit Protocol(std::shared_ptr<Connection> connection) : connection(std::move(connection))
	{
		if (deflateInit2(&zstream, Z_BEST_SPEED, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY) != Z_OK) {
			std::cout << "ZLIB initialization error: " << (zstream.msg ? zstream.msg : "unknown") << std::endl;
		}
	}
	virtual ~Protocol();

	// non-copyable
	Protocol(const Protocol&) = delete;
	Protocol& operator=(const Protocol&) = delete;

	virtual void parsePacket(NetworkMessage&) {}

	virtual void onSendMessage(const std::shared_ptr<OutputMessage>& msg);
	void onRecvMessage(NetworkMessage& msg);
	virtual void onRecvFirstMessage(NetworkMessage& msg) = 0;
	virtual void onConnect() {}

	bool isConnectionExpired() const { return connection.expired(); }

	std::shared_ptr<Connection> getConnection() const { return connection.lock(); }

	Connection::Address getIP() const;

	// Use this function for autosend messages only
	std::shared_ptr<OutputMessage> getOutputBuffer(int32_t size);

	std::shared_ptr<OutputMessage>& getCurrentBuffer() { return outputBuffer; }

	void send(std::shared_ptr<OutputMessage> msg) const
	{
		if (const auto& connection = getConnection()) {
			connection->send(msg);
		}
	}

	uint32_t getNextSequenceId()
	{
		const auto sequence = ++sequenceNumber;
		if (sequenceNumber >= static_cast<uint32_t>(std::numeric_limits<int32_t>::max())) {
			sequenceNumber = 0;
		}

		return sequence;
	}

protected:
	static constexpr size_t RSA_BUFFER_LENGTH = 128;

	void disconnect() const
	{
		if (const auto& connection = getConnection()) {
			connection->close();
		}
	}
	void enableXTEAEncryption() { encryptionEnabled = true; }
	void setXTEAKey(const xtea::key& key) { this->key = xtea::expand_key(key); }

	static bool RSA_decrypt(NetworkMessage& msg);

	bool deflateMessage(OutputMessage& msg);

	void setRawMessages(bool value) { rawMessages = value; }

	virtual void release() {}

private:
	friend class Connection;

	std::shared_ptr<OutputMessage> outputBuffer;

	const std::weak_ptr<Connection> connection;
	xtea::round_keys key;
	uint32_t sequenceNumber = 0;
	bool encryptionEnabled = false;
	bool rawMessages = false;

	z_stream zstream{};
};

#endif // FS_PROTOCOL_H
