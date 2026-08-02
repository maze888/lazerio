package main

import (
	"fmt"
	"io"
	"net"
	"os"
	"path/filepath"
)

func main() {
	// 1. 명령줄 인자 개수 검증
	if len(os.Args) < 4 {
		fmt.Printf("사용법: %s <IP> <PORT> <파일명>\n", filepath.Base(os.Args[0]))
		fmt.Printf("예시  : %s 127.0.0.1 8080 sample.txt\n", filepath.Base(os.Args[0]))
		os.Exit(1)
	}

	ip := os.Args[1]
	port := os.Args[2]
	filePath := os.Args[3]

	address := net.JoinHostPort(ip, port)

	// 2. 파일 열기
	file, err := os.Open(filePath)
	if err != nil {
		fmt.Fprintf(os.Stderr, "에러: 파일을 열 수 없습니다: %v\n", err)
		os.Exit(1)
	}
	defer file.Close()

	// 3. 소켓 연결 (TCP)
	fmt.Printf("[%s] 연결 시도 중...\n", address)
	conn, err := net.Dial("tcp", address)
	if err != nil {
		fmt.Fprintf(os.Stderr, "에러: 서버 연결 실패 (%s): %v\n", address, err)
		os.Exit(1)
	}
	defer conn.Close()

	fmt.Println("연결 성공. 파일 전송을 시작합니다...")

	// 4. 소켓으로 파일 내용 전송
	// io.Copy는 메모리에 파일 전체를 올리지 않고 스트리밍 방식으로 전송하여 대용량 파일도 안전하게 처리합니다.
	written, err := io.Copy(conn, file)
	if err != nil {
		fmt.Fprintf(os.Stderr, "에러: 데이터 전송 중 오류 발생: %v\n", err)
		os.Exit(1)
	}

	fmt.Printf("전송 완료: 총 %d 바이트를 보냈습니다.\n", written)
}
