CXXFLAGS = -std=c++17 -Os -Wall -Wextra
all: fake_worker client
%: %.cpp ../source/protocol.hpp
	$(CXX) $(CXXFLAGS) $< -o $@
test: all
	./client ./fake_worker
