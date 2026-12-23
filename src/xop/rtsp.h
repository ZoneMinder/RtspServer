// PHZ
// 2018-6-8

#ifndef XOP_RTSP_H
#define XOP_RTSP_H

#include <cstdio>
#include <string>
#include "Authenticator.h"
#include "MediaSession.h"
#include "RtspMessage.h"
#include "net/Acceptor.h"
#include "net/EventLoop.h"
#include "net/Socket.h"
#include "net/Timer.h"

namespace xop
{

struct RtspUrlInfo
{
	std::string url;
	std::string ip;
	uint16_t port;
	std::string suffix;
};

class Rtsp : public std::enable_shared_from_this<Rtsp>
{
public:
	Rtsp() : has_auth_info_(false), authenticator_(nullptr) {}
	virtual ~Rtsp() {}

  virtual void SetAuthenticator(std::shared_ptr<Authenticator>authenticator) 
  {
    std::cerr << "Setting Authenticator" << std::endl;
    authenticator_ = authenticator;
		has_auth_info_ = true;
	}

	virtual void SetVersion(std::string version) // SDP Session Name
	{ version_ = std::move(version); }

	virtual std::string GetVersion()
	{ return version_; }

	virtual std::string GetRtspUrl()
	{ return rtsp_url_info_.url; }

	bool ParseRtspUrl(std::string url)
	{
		if (!SplitRtspUrl(url, rtsp_url_info_.ip, rtsp_url_info_.port, rtsp_url_info_.suffix))
		{
			//LOG("%s was illegal.\n", url.c_str());
			return false;
		}

		rtsp_url_info_.url = url;
		return true;
	}

protected:
	friend class RtspConnection;

	virtual MediaSession::Ptr LookMediaSession(const std::string& suffix)
	{ return nullptr; }

	virtual MediaSession::Ptr LookMediaSession(MediaSessionId sessionId)
	{ return nullptr; }

	bool has_auth_info_ = false;
  std::shared_ptr<Authenticator> authenticator_;
	std::string version_;
	struct RtspUrlInfo rtsp_url_info_;
};

}

#endif


