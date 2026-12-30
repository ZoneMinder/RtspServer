#include "DigestAuthenticator.h"
#include "md5/md5.hpp" 

using namespace xop;

DigestAuthenticator::DigestAuthenticator(std::string realm, std::string username, std::string password)
	: realm_(realm)
	, username_(username)
	, password_(password)
{

}

DigestAuthenticator::~DigestAuthenticator()
{

}

std::string DigestAuthenticator::GetResponse(std::string nonce, std::string cmd, std::string url)
{
	//md5(md5(<username>:<realm> : <password>) :<nonce> : md5(<cmd>:<url>))

	auto hex1 = md5::md5_hash_hex(username_ + ":" + realm_ + ":" + password_);
	auto hex2 = md5::md5_hash_hex(cmd + ":" + url);
	auto response = md5::md5_hash_hex(hex1 + ":" + nonce + ":" + hex2);
	return response;
}

bool DigestAuthenticator::Authenticate(
    std::shared_ptr<RtspRequest> rtsp_request)
{
  std::string cmd = rtsp_request->MethodToString[rtsp_request->GetMethod()];
  std::string url = rtsp_request->GetRtspUrl();

  std::string given = rtsp_request->GetAuthResponse();
  if (given.empty()) {
    return false;
  }

  // The request does not say which nonce it answers, so try each one that is
  // still good. Every one is compared in full, so the time taken does not show
  // how much of a response was right.
  std::lock_guard<std::mutex> lock(mutex_);
  DropOldNonces();
  bool found = false;
  for (const auto &issued : nonces_) {
    std::string expected = GetResponse(issued.first, cmd, url);
    unsigned char diff = (expected.size() != given.size());
    for (size_t i = 0; i < expected.size() && i < given.size(); i++) {
      diff |= (unsigned char)(expected[i] ^ given[i]);
    }
    found |= (diff == 0);
  }
  return found;
}

void DigestAuthenticator::DropOldNonces()
{
  auto now = std::chrono::steady_clock::now();
  while (!nonces_.empty() && (now - nonces_.front().second > std::chrono::seconds(60) || nonces_.size() > kMaxNonces)) {
    nonces_.pop_front();
  }
}

size_t DigestAuthenticator::GetFailedResponse(
    std::shared_ptr<RtspRequest> rtsp_request,
    std::shared_ptr<char> buf,
    size_t size)
{
  // Each failed request gets a nonce of its own and the earlier ones stay good
  // for a while. With a single nonce, any other client's request replaced the
  // one a client was about to answer, and nothing ever retired a nonce.
  std::string nonce = md5::generate_nonce();
  {
    std::lock_guard<std::mutex> lock(mutex_);
    nonces_.emplace_back(nonce, std::chrono::steady_clock::now());
    DropOldNonces();
  }
  return rtsp_request->BuildUnauthorizedRes(buf.get(), size, realm_.c_str(), nonce.c_str());
}
