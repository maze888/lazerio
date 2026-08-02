package main

import (
	"fmt"
	"io"
	"net"
	"os"
)

func main() {
	if len(os.Args) < 4 {
		fmt.Printf("사용법: %s <IP> <PORT> <파일명>\n", os.Args[0])
		fmt.Printf("예시: %s 127.0.0.1 8080 output.log\n", os.Args[0])
		os.Exit(1)
	}

	ip := os.Args[1]
	port := os.Args[2]
	filename := os.Args[3]

	address := net.JoinHostPort(ip, port)

	// 1. 기존 파일이 존재하면 삭제 (파일이 없는 경우 발생하는 에러는 무시)
	if err := os.Remove(filename); err != nil && !os.IsNotExist(err) {
		fmt.Fprintf(os.Stderr, "기존 파일 삭제 실패 (%s): %v\n", filename, err)
		os.Exit(1)
	}

	// 2. 파일 오픈 ('a' 모드)
	file, err := os.OpenFile(filename, os.O_CREATE|os.O_WRONLY|os.O_APPEND, 0644)
	if err != nil {
		fmt.Fprintf(os.Stderr, "파일 오픈 실패 (%s): %v\n", filename, err)
		os.Exit(1)
	}
	defer file.Close()

	// 3. TCP 연결
	fmt.Printf("[%s] 연결 시도 중...\n", address)
	conn, err := net.Dial("tcp", address)
	if err != nil {
		fmt.Fprintf(os.Stderr, "연결 실패: %v\n", err)
		os.Exit(1)
	}
	defer conn.Close()

	fmt.Printf("[%s] 연결 성공. 수신 데이터를 '%s' 파일에 기록합니다.\n", address, filename)

	// 4. 소켓 데이터 읽기 및 저장
	written, err := io.Copy(file, conn)
	if err != nil {
		fmt.Fprintf(os.Stderr, "데이터 수신 및 저장 중 오류 발생: %v\n", err)
		os.Exit(1)
	}

	fmt.Printf("수신 완료: 총 %d 바이트가 '%s' 파일에 저장되었습니다.\n", written, filename)
}
